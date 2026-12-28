#include "abi/body_abi.h"
#include "abi/gpr_liveness.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <utility>

#include "codegen/decode.h"
#include "codegen/x87_semantics.h"

namespace age::engine::abi {
namespace {

using namespace age::engine::codegen;

constexpr u8 kGprBit(Gpr32 reg) {
    return static_cast<u8>(1u << static_cast<u8>(reg));
}

constexpr u8 kBitEax = kGprBit(Gpr32::Eax);
constexpr u8 kBitEcx = kGprBit(Gpr32::Ecx);
constexpr u8 kBitEdx = kGprBit(Gpr32::Edx);
constexpr u8 kBitEbx = kGprBit(Gpr32::Ebx);
constexpr u8 kBitEsi = kGprBit(Gpr32::Esi);
constexpr u8 kBitEdi = kGprBit(Gpr32::Edi);
constexpr u8 kOtherRegMask = static_cast<u8>(kBitEbx | kBitEsi | kBitEdi);
constexpr u8 kTrackMask =
    static_cast<u8>(kBitEax | kBitEcx | kBitEdx | kOtherRegMask);

// MSVC SEH frame helper in the pinned AGE.EXE: the caller of __SEH_prolog4
// has no inline `push ebp; mov ebp, esp`; the helper performs the frame setup.
constexpr guest_ea kSehProlog4Ea = 0x004F1230u;
// MSVC C++ EH frame helpers in the pinned AGE.EXE: __EH_prolog3,
// __EH_prolog3_catch, __EH_prolog3_GS and __EH_prolog3_catch_GS. Their entry
// shape is `push imm (frame size); mov eax, imm32 (handler); call helper` and
// they preserve ECX/EDX (fastcall `this` / arguments).
constexpr guest_ea kEhProlog3HelperEas[] = {
    0x004EFA56u,
    0x004EFA89u,
    0x004EFABFu,
    0x004EFAF5u,
};

bool is_eh_prolog3_helper_ea(guest_ea ea) {
    for (const guest_ea helper : kEhProlog3HelperEas) {
        if (ea == helper) return true;
    }
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

std::string hex8(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

bool is_gpr32(const Operand& operand, Gpr32* out = nullptr) {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32) {
        return false;
    }
    if (out != nullptr) {
        *out = static_cast<Gpr32>(operand.reg.index);
    }
    return true;
}

bool is_push_ebp(const DecodedInsn& insn) {
    if (insn.op != Op::Push || insn.operand_count != 1) {
        return false;
    }
    Gpr32 reg = Gpr32::Eax;
    return is_gpr32(insn.operands[0], &reg) && reg == Gpr32::Ebp;
}

bool is_mov_ebp_esp(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count < 2) {
        return false;
    }
    Gpr32 dst = Gpr32::Eax;
    Gpr32 src = Gpr32::Eax;
    return is_gpr32(insn.operands[0], &dst) &&
           is_gpr32(insn.operands[1], &src) && dst == Gpr32::Ebp &&
           src == Gpr32::Esp;
}

bool is_push_imm(const DecodedInsn& insn, u64* value) {
    if (insn.op != Op::Push || insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Imm) {
        return false;
    }
    if (value != nullptr) {
        *value = insn.operands[0].imm;
    }
    return true;
}

bool is_mov_eax_imm32(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Eax) ||
        dst.width_bits != 32) {
        return false;
    }
    return src.kind == OperandKind::Imm && src.width_bits == 32 &&
           src.imm_width_bits == 32;
}

bool is_push_reg(const DecodedInsn& insn, u8* index) {
    if (insn.op != Op::Push || insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Reg ||
        insn.operands[0].reg.cls != RegClass::Gpr32) {
        return false;
    }
    if (index != nullptr) {
        *index = insn.operands[0].reg.index;
    }
    return true;
}

constexpr std::uint32_t kAllocaProbeEa = 0x004E7480u;

bool is_call_alloca_probe(const DecodedInsn& insn) {
    if (insn.op != Op::Call) {
        return false;
    }
    if (insn.branch == BranchKind::Direct && insn.branch_target.has_value()) {
        return *insn.branch_target == kAllocaProbeEa;
    }
    return insn.operand_count == 1 &&
           insn.operands[0].kind == OperandKind::Imm &&
           static_cast<std::uint32_t>(insn.operands[0].imm) ==
               kAllocaProbeEa;
}

bool is_sub_esp_imm(const DecodedInsn& insn) {
    if (insn.op != Op::Sub || insn.operand_count != 2) {
        return false;
    }
    Gpr32 dst = Gpr32::Eax;
    return is_gpr32(insn.operands[0], &dst) && dst == Gpr32::Esp &&
           insn.operands[1].kind == OperandKind::Imm;
}

bool is_fs0_read(const DecodedInsn& insn) {
    if (insn.seg_override != SegOverride::Fs || insn.operand_count < 2) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    return dst.kind == OperandKind::Reg && src.kind == OperandKind::Mem &&
           !src.mem.has_base && !src.mem.has_index && src.mem.disp == 0;
}

bool is_fs0_write(const DecodedInsn& insn, Gpr32* reg_out) {
    if (insn.seg_override != SegOverride::Fs || insn.operand_count < 2) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Mem || src.kind != OperandKind::Reg ||
        dst.mem.has_base || dst.mem.has_index || dst.mem.disp != 0 ||
        src.reg.cls != RegClass::Gpr32) {
        return false;
    }
    *reg_out = static_cast<Gpr32>(src.reg.index);
    return true;
}

struct FrameInfo {
    BodyFrameKind kind = BodyFrameKind::Unknown;
    bool has_prologue = false;
    bool eh_plain_prologue = false;
    bool fuzzy_sp_aligned = false;
    std::size_t fuzzy_sp_ebp_setup_index = 0;
    std::size_t prologue_last_index = 0;
};

bool is_plain_insn(const DecodedInsn& insn) {
    return !insn.lock && insn.rep == 0 &&
           insn.seg_override == SegOverride::None;
}

bool is_contiguous_pair(const DecodedInsn& a, const DecodedInsn& b) {
    return static_cast<guest_ea>(a.ea + a.length) == b.ea;
}

bool is_mov_ebx_esp(const DecodedInsn& insn) {
    if (!is_plain_insn(insn) || insn.op != Op::Mov || insn.operand_count != 2) {
        return false;
    }
    Gpr32 dst = Gpr32::Eax;
    Gpr32 src = Gpr32::Eax;
    return is_gpr32(insn.operands[0], &dst) &&
           is_gpr32(insn.operands[1], &src) && dst == Gpr32::Ebx &&
           src == Gpr32::Esp;
}

bool is_mov_esp_ebx(const DecodedInsn& insn) {
    if (!is_plain_insn(insn) || insn.op != Op::Mov || insn.operand_count != 2) {
        return false;
    }
    Gpr32 dst = Gpr32::Eax;
    Gpr32 src = Gpr32::Eax;
    return is_gpr32(insn.operands[0], &dst) &&
           is_gpr32(insn.operands[1], &src) && dst == Gpr32::Esp &&
           src == Gpr32::Ebx;
}

bool is_esp_alu_imm(const DecodedInsn& insn, Op op, u32 expected_imm) {
    if (!is_plain_insn(insn) || insn.op != op || insn.operand_count != 2) {
        return false;
    }
    Gpr32 dst = Gpr32::Eax;
    if (!is_gpr32(insn.operands[0], &dst) || dst != Gpr32::Esp ||
        insn.operands[1].kind != OperandKind::Imm) {
        return false;
    }
    return static_cast<u32>(insn.operands[1].imm) == expected_imm;
}

bool is_pop_ebx_insn(const DecodedInsn& insn) {
    if (!is_plain_insn(insn) || insn.op != Op::Pop || insn.operand_count != 1) {
        return false;
    }
    Gpr32 reg = Gpr32::Eax;
    return is_gpr32(insn.operands[0], &reg) && reg == Gpr32::Ebx;
}

bool is_bare_ebx_read(const DecodedInsn& insn) {
    // Check implicit EBX reads (e.g. cmpxchg8b, xlat/xlatb) via the hidden
    // bits of gpr_read_mask (gpr_read_mask & ~visible_gpr_read_mask).
    const u8 hidden_read_mask =
        static_cast<u8>(insn.gpr_read_mask & ~insn.visible_gpr_read_mask);
    if ((hidden_read_mask & kBitEbx) != 0) return true;
    if (insn.mnemonic == "cmpxchg8b" || insn.mnemonic == "xlat" ||
        insn.mnemonic == "xlatb") {
        return true;
    }
    for (u8 k = 0; k < insn.operand_count; ++k) {
        const Operand& op = insn.operands[k];
        if (op.kind != OperandKind::Reg || !op.read) continue;
        if ((op.reg.cls == RegClass::Gpr32 || op.reg.cls == RegClass::Gpr16) &&
            op.reg.index == static_cast<u8>(Gpr32::Ebx)) {
            return true;
        }
        if (op.reg.cls == RegClass::Gpr8 &&
            (op.reg.index == 3 || op.reg.index == 7)) {
            return true;
        }
    }
    return false;
}

bool match_fuzzy_sp_prologue(const std::vector<DecodedInsn>& insns,
                             std::size_t push_index,
                             std::size_t* ebp_setup_index) {
    if (push_index + 8 >= insns.size()) return false;
    const DecodedInsn& k0 = insns[push_index];
    const DecodedInsn& k1 = insns[push_index + 1];
    u8 reg = 0;
    if (!is_plain_insn(k0) || !is_push_reg(k0, &reg) ||
        reg != static_cast<u8>(Gpr32::Ebx)) {
        return false;
    }
    if (!is_contiguous_pair(k0, k1) || !is_mov_ebx_esp(k1)) return false;

    std::size_t align_index = 0;
    const std::size_t pad0 = push_index + 2;
    if (is_esp_alu_imm(insns[pad0], Op::Sub, 8u) &&
        is_contiguous_pair(k1, insns[pad0])) {
        align_index = pad0 + 1;
    } else if (pad0 + 1 < insns.size() &&
               is_contiguous_pair(k1, insns[pad0]) &&
               is_contiguous_pair(insns[pad0], insns[pad0 + 1]) &&
               is_plain_insn(insns[pad0]) && is_push_reg(insns[pad0], &reg) &&
               reg == static_cast<u8>(Gpr32::Ecx) &&
               is_plain_insn(insns[pad0 + 1]) &&
               is_push_reg(insns[pad0 + 1], &reg) &&
               reg == static_cast<u8>(Gpr32::Ecx)) {
        align_index = pad0 + 2;
    } else {
        return false;
    }
    if (align_index + 5 >= insns.size()) return false;
    if (!is_contiguous_pair(insns[align_index - 1], insns[align_index])) {
        return false;
    }
    for (std::size_t j = 0; j < 5; ++j) {
        if (!is_contiguous_pair(insns[align_index + j],
                                insns[align_index + j + 1])) {
            return false;
        }
    }
    const DecodedInsn& a0 = insns[align_index];
    const DecodedInsn& a1 = insns[align_index + 1];
    const DecodedInsn& a2 = insns[align_index + 2];
    const DecodedInsn& a3 = insns[align_index + 3];
    const DecodedInsn& a4 = insns[align_index + 4];
    const DecodedInsn& a5 = insns[align_index + 5];

    if (!is_esp_alu_imm(a0, Op::And, 0xFFFFFFF0u)) return false;
    if (!is_esp_alu_imm(a1, Op::Add, 4u)) return false;
    if (!is_plain_insn(a2) || !is_push_ebp(a2)) return false;
    // mov ebp, [ebx+4]
    if (!is_plain_insn(a3) || a3.op != Op::Mov || a3.operand_count != 2 ||
        a3.operands[0].kind != OperandKind::Reg ||
        a3.operands[0].reg.cls != RegClass::Gpr32 ||
        a3.operands[0].reg.index != static_cast<u8>(Gpr32::Ebp) ||
        a3.operands[0].width_bits != 32 ||
        a3.operands[1].kind != OperandKind::Mem ||
        a3.operands[1].width_bits != 32 ||
        !a3.operands[1].mem.has_base ||
        a3.operands[1].mem.base.cls != RegClass::Gpr32 ||
        a3.operands[1].mem.base.index != static_cast<u8>(Gpr32::Ebx) ||
        a3.operands[1].mem.has_index || a3.operands[1].mem.disp != 4) {
        return false;
    }
    // mov [esp+4], ebp
    if (!is_plain_insn(a4) || a4.op != Op::Mov || a4.operand_count != 2 ||
        a4.operands[0].kind != OperandKind::Mem ||
        a4.operands[0].width_bits != 32 ||
        !a4.operands[0].mem.has_base ||
        a4.operands[0].mem.base.cls != RegClass::Gpr32 ||
        a4.operands[0].mem.base.index != static_cast<u8>(Gpr32::Esp) ||
        a4.operands[0].mem.has_index || a4.operands[0].mem.disp != 4 ||
        a4.operands[1].kind != OperandKind::Reg ||
        a4.operands[1].reg.cls != RegClass::Gpr32 ||
        a4.operands[1].reg.index != static_cast<u8>(Gpr32::Ebp) ||
        a4.operands[1].width_bits != 32) {
        return false;
    }
    if (!is_plain_insn(a5) || !is_mov_ebp_esp(a5)) return false;

    const std::size_t setup_idx = align_index + 5;
    // Body safety constraint: EBX is the entry frame pointer throughout the
    // function body. No write to EBX/BX/BL/BH and no bare EBX read may appear
    // after `mov ebp, esp`, except the epilogue `pop ebx` right after
    // `mov esp, ebx` and right before `ret [imm]`.
    for (std::size_t j = setup_idx + 1; j < insns.size(); ++j) {
        const DecodedInsn& insn = insns[j];
        if (is_pop_ebx_insn(insn) && j > setup_idx + 1 &&
            j + 1 < insns.size() &&
            is_mov_esp_ebx(insns[j - 1]) &&
            is_contiguous_pair(insns[j - 1], insn) &&
            is_contiguous_pair(insn, insns[j + 1]) &&
            insns[j + 1].op == Op::Ret) {
            continue;
        }
        if (is_mov_esp_ebx(insn) && j + 2 < insns.size() &&
            is_pop_ebx_insn(insns[j + 1]) &&
            is_contiguous_pair(insn, insns[j + 1]) &&
            is_contiguous_pair(insns[j + 1], insns[j + 2]) &&
            insns[j + 2].op == Op::Ret) {
            continue;
        }
        if ((insn.gpr_write_mask & kBitEbx) != 0) return false;
        if (is_bare_ebx_read(insn)) return false;
    }
    if (ebp_setup_index != nullptr) *ebp_setup_index = setup_idx;
    return true;
}

bool is_add_or_sub_ecx_imm(const DecodedInsn& insn) {
    return (insn.op == Op::Sub || insn.op == Op::Add) &&
           insn.operand_count == 2 && !insn.lock && insn.rep == 0 &&
           insn.seg_override == SegOverride::None &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == static_cast<u8>(Gpr32::Ecx) &&
           insn.operands[1].kind == OperandKind::Imm;
}

bool match_adjustor_thunk_prefix(const std::vector<DecodedInsn>& insns,
                                 std::size_t entry_index,
                                 std::size_t* target_index_out) {
    if (entry_index >= insns.size()) return false;
    std::size_t i = entry_index;
    std::size_t adj_count = 0;
    while (i < insns.size() && is_add_or_sub_ecx_imm(insns[i])) {
        if (adj_count > 0 && !is_contiguous_pair(insns[i - 1], insns[i])) {
            return false;
        }
        ++adj_count;
        ++i;
    }
    if (adj_count == 0 || i >= insns.size() ||
        !is_contiguous_pair(insns[i - 1], insns[i])) {
        return false;
    }
    const DecodedInsn& jmp = insns[i];
    if (jmp.op != Op::Jmp || jmp.flow != FlowClass::Jump ||
        jmp.branch != BranchKind::Direct || !jmp.branch_target.has_value() ||
        jmp.lock || jmp.rep != 0 || jmp.seg_override != SegOverride::None) {
        return false;
    }
    const guest_ea target_ea = *jmp.branch_target;
    for (std::size_t k = 0; k < insns.size(); ++k) {
        if (insns[k].ea == target_ea) {
            if (k >= entry_index && k <= i) return false;
            if (target_index_out != nullptr) *target_index_out = k;
            return true;
        }
    }
    return false;
}

// Mirrors the decode-only standard/EH prologue recognition used by the
// skeleton-lite measurement: only the prologue shape is needed here, not a
// complete frame or unwind model.
FrameInfo detect_frame(const std::vector<DecodedInsn>& insns) {
    FrameInfo info;
    if (insns.size() < 2) {
        info.kind = BodyFrameKind::Frameless;
        return info;
    }
    std::size_t base_index = 0;
    match_adjustor_thunk_prefix(insns, 0, &base_index);
    if (base_index + 2 > insns.size()) {
        info.kind = BodyFrameKind::Frameless;
        return info;
    }
    const bool hotpatch =
        insns[base_index].op == Op::Mov &&
        insns[base_index].operand_count >= 2 &&
        insns[base_index].operands[0].kind == OperandKind::Reg &&
        insns[base_index].operands[1].kind == OperandKind::Reg &&
        insns[base_index].operands[0].reg.cls == RegClass::Gpr32 &&
        insns[base_index].operands[1].reg.cls == RegClass::Gpr32 &&
        insns[base_index].operands[0].reg.index == static_cast<u8>(Gpr32::Edi) &&
        insns[base_index].operands[1].reg.index == static_cast<u8>(Gpr32::Edi);
    const std::size_t push_index = base_index + (hotpatch ? 1 : 0);
    // MSVC __SEH_prolog4 frame shape:
    //   push imm (frame/scope); push imm32 (handler); call __SEH_prolog4
    // The helper owns the EBP frame setup, so the entry itself has no
    // `push ebp; mov ebp, esp`. Recognize the exact entry shape as EhEbp with
    // the three-instruction prologue so [ebp-d] locals and frame_base() work.
    if (!hotpatch && base_index + 3 <= insns.size() &&
        insns[base_index].op == Op::Push &&
        insns[base_index].operand_count == 1 &&
        insns[base_index].operands[0].kind == OperandKind::Imm &&
        !insns[base_index].lock && insns[base_index].rep == 0 &&
        insns[base_index].seg_override == SegOverride::None &&
        insns[base_index + 1].op == Op::Push &&
        insns[base_index + 1].operand_count == 1 &&
        insns[base_index + 1].operands[0].kind == OperandKind::Imm &&
        insns[base_index + 1].operands[0].imm_width_bits == 32 &&
        !insns[base_index + 1].lock && insns[base_index + 1].rep == 0 &&
        insns[base_index + 1].seg_override == SegOverride::None &&
        insns[base_index + 2].op == Op::Call &&
        insns[base_index + 2].branch == BranchKind::Direct &&
        insns[base_index + 2].branch_target.has_value() &&
        *insns[base_index + 2].branch_target == kSehProlog4Ea &&
        insns[base_index].ea + insns[base_index].length ==
            insns[base_index + 1].ea &&
        insns[base_index + 1].ea + insns[base_index + 1].length ==
            insns[base_index + 2].ea) {
        info.kind = BodyFrameKind::EhEbp;
        info.has_prologue = true;
        info.prologue_last_index = base_index + 2;
        return info;
    }
    // MSVC __EH_prolog3* frame shape:
    //   push imm (frame size); mov eax, imm32 (handler); call __EH_prolog3*
    // The helper owns the EBP frame setup and preserves ECX/EDX.
    if (!hotpatch && base_index + 3 <= insns.size() &&
        is_push_imm(insns[base_index], nullptr) &&
        is_mov_eax_imm32(insns[base_index + 1]) &&
        insns[base_index + 2].op == Op::Call &&
        insns[base_index + 2].branch == BranchKind::Direct &&
        insns[base_index + 2].branch_target.has_value() &&
        is_eh_prolog3_helper_ea(*insns[base_index + 2].branch_target) &&
        insns[base_index].ea + insns[base_index].length ==
            insns[base_index + 1].ea &&
        insns[base_index + 1].ea + insns[base_index + 1].length ==
            insns[base_index + 2].ea) {
        info.kind = BodyFrameKind::EhEbp;
        info.has_prologue = true;
        info.prologue_last_index = base_index + 2;
        return info;
    }
    std::size_t fuzzy_ebp_setup = 0;
    if ((!hotpatch || is_contiguous_pair(insns[base_index], insns[base_index + 1])) &&
        match_fuzzy_sp_prologue(insns, push_index, &fuzzy_ebp_setup)) {
        std::size_t last = fuzzy_ebp_setup;
        for (std::size_t index = fuzzy_ebp_setup + 1; index < insns.size();
             ++index) {
            const DecodedInsn& insn = insns[index];
            if (is_sub_esp_imm(insn)) {
                last = index;
                continue;
            }
            u8 reg = 0;
            if (insn.op == Op::Push && is_push_reg(insn, &reg) &&
                (reg == static_cast<u8>(Gpr32::Esi) ||
                 reg == static_cast<u8>(Gpr32::Edi))) {
                last = index;
                continue;
            }
            break;
        }
        info.kind = BodyFrameKind::StandardEbp;
        info.has_prologue = true;
        info.fuzzy_sp_aligned = true;
        info.fuzzy_sp_ebp_setup_index = fuzzy_ebp_setup;
        info.prologue_last_index = last;
        return info;
    }
    if (insns.size() < push_index + 2 ||
        !(is_push_ebp(insns[push_index]) &&
          is_mov_ebp_esp(insns[push_index + 1]))) {
        info.kind = BodyFrameKind::Frameless;
        return info;
    }

    // C++ EH prologue: push -1; push handler; mov r, fs:[0]; push r; ...
    if (!hotpatch && base_index + 6 <= insns.size()) {
        u64 minus_one = 0;
        const bool e2 =
            is_push_imm(insns[base_index + 2], &minus_one) &&
            minus_one == 0xFFFFFFFFull;
        const bool e3 = is_push_imm(insns[base_index + 3], nullptr);
        u8 fs_reg = 0;
        bool e4 = is_fs0_read(insns[base_index + 4]) &&
                  insns[base_index + 4].operands[0].kind == OperandKind::Reg &&
                  insns[base_index + 4].operands[0].reg.cls == RegClass::Gpr32 &&
                  insns[base_index + 4].operands[0].reg.index != static_cast<u8>(Gpr32::Ebp) &&
                  insns[base_index + 4].operands[0].reg.index != static_cast<u8>(Gpr32::Esp);
        if (e4) {
            fs_reg = insns[base_index + 4].operands[0].reg.index;
        }
        const bool e5 =
            is_push_reg(insns[base_index + 5], nullptr) &&
            static_cast<u8>(insns[base_index + 5].operands[0].reg.index) == fs_reg;
        if (e2 && e3 && e4 && e5) {
            std::size_t index = base_index + 6;
            bool gs_seen = false;
            bool pending_alloca_mov = false;
            while (index < insns.size()) {
                const DecodedInsn& insn = insns[index];
                if (is_sub_esp_imm(insn)) {
                    ++index;
                    continue;
                }
                if (!pending_alloca_mov && is_mov_eax_imm32(insn)) {
                    pending_alloca_mov = true;
                    ++index;
                    continue;
                }
                if (pending_alloca_mov && is_call_alloca_probe(insn)) {
                    pending_alloca_mov = false;
                    ++index;
                    continue;
                }
                if (insn.op == Op::Lea) {
                    bool ok = false;
                    if (insn.operand_count >= 2 &&
                        insn.operands[0].kind == OperandKind::Reg &&
                        insn.operands[0].reg.cls == RegClass::Gpr32 &&
                        insn.operands[1].kind == OperandKind::Mem) {
                        const MemOperand& mem = insn.operands[1].mem;
                        ok = mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                             mem.base.index == static_cast<u8>(Gpr32::Ebp) &&
                             !mem.has_index && mem.disp < 0 &&
                             insn.operands[1].width_bits == 32;
                    }
                    if (ok && index + 1 < insns.size()) {
                        Gpr32 node_reg = Gpr32::Eax;
                        if (is_fs0_write(insns[index + 1], &node_reg) &&
                            static_cast<u8>(node_reg) ==
                                insns[index].operands[0].reg.index) {
                            info.kind = BodyFrameKind::EhEbp;
                            info.has_prologue = true;
                            info.eh_plain_prologue = true;
                            info.prologue_last_index = index + 1;
                            return info;
                        }
                    }
                    info.kind = BodyFrameKind::EhPartial;
                    return info;
                }
                if (insn.op == Op::Push) {
                    u8 reg = 0;
                    if (!is_push_reg(insn, &reg) ||
                        reg == static_cast<u8>(Gpr32::Esp) ||
                        reg == static_cast<u8>(Gpr32::Ebp)) {
                        info.kind = BodyFrameKind::EhPartial;
                        return info;
                    }
                    ++index;
                    continue;
                }
                // GS cookie triple: mov r,[abs32]; xor r,ebp; mov [ebp+neg],r
                // or push r.
                const bool abs_read =
                    insn.op == Op::Mov && insn.operand_count >= 2 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[1].kind == OperandKind::Mem &&
                    !insn.operands[1].mem.has_base &&
                    !insn.operands[1].mem.has_index &&
                    insn.operands[0].reg.cls == RegClass::Gpr32;
                if (abs_read && index + 2 < insns.size()) {
                    const u8 abs_reg = insn.operands[0].reg.index;
                    const DecodedInsn& middle = insns[index + 1];
                    const DecodedInsn& last = insns[index + 2];
                    Gpr32 mid_dst = Gpr32::Eax;
                    Gpr32 mid_src = Gpr32::Eax;
                    const bool middle_ok =
                        middle.op == Op::Xor && middle.operand_count >= 2 &&
                        is_gpr32(middle.operands[0], &mid_dst) &&
                        static_cast<u8>(mid_dst) == abs_reg &&
                        is_gpr32(middle.operands[1], &mid_src) &&
                        mid_src == Gpr32::Ebp;
                    bool last_ok = false;
                    if (last.op == Op::Mov && last.operand_count >= 2 &&
                        last.operands[0].kind == OperandKind::Mem &&
                        last.operands[1].kind == OperandKind::Reg &&
                        last.operands[1].reg.cls == RegClass::Gpr32 &&
                        last.operands[1].reg.index == abs_reg) {
                        const MemOperand& mem = last.operands[0].mem;
                        last_ok = mem.has_base &&
                                  mem.base.cls == RegClass::Gpr32 &&
                                  mem.base.index == static_cast<u8>(Gpr32::Ebp) &&
                                  !mem.has_index && mem.disp < 0;
                    }
                    if (last.op == Op::Push && last.operand_count == 1 &&
                        last.operands[0].kind == OperandKind::Reg &&
                        last.operands[0].reg.cls == RegClass::Gpr32 &&
                        last.operands[0].reg.index == abs_reg) {
                        last_ok = true;
                    }
                    if (!middle_ok || !last_ok || gs_seen) {
                        info.kind = BodyFrameKind::EhPartial;
                        return info;
                    }
                    gs_seen = true;
                    index += 3;
                    continue;
                }
                info.kind = BodyFrameKind::EhPartial;
                return info;
            }
            info.kind = BodyFrameKind::EhPartial;
            return info;
        }
    }

    std::size_t last = push_index + 1;
    bool pending_alloca_mov = false;
    for (std::size_t index = push_index + 2; index < insns.size(); ++index) {
        const DecodedInsn& insn = insns[index];
        if (is_sub_esp_imm(insn)) {
            if (!pending_alloca_mov) {
                last = index;
            }
            continue;
        }
        if (!pending_alloca_mov && is_mov_eax_imm32(insn)) {
            pending_alloca_mov = true;
            continue;
        }
        if (pending_alloca_mov && is_call_alloca_probe(insn)) {
            pending_alloca_mov = false;
            last = index;
            continue;
        }
        u8 reg = 0;
        if (insn.op == Op::Push && is_push_reg(insn, &reg) &&
            reg != static_cast<u8>(Gpr32::Ebp) &&
            (reg == static_cast<u8>(Gpr32::Ebx) ||
             reg == static_cast<u8>(Gpr32::Esi) ||
             reg == static_cast<u8>(Gpr32::Edi))) {
            if (!pending_alloca_mov) {
                last = index;
            }
            continue;
        }
        break;
    }
    info.kind = BodyFrameKind::StandardEbp;
    info.has_prologue = true;
    info.prologue_last_index = last;
    return info;
}

int gpr32_index_of(const codegen::Reg& reg) {
    if (reg.cls == codegen::RegClass::Gpr32 ||
        reg.cls == codegen::RegClass::Gpr16) {
        return reg.index < 8 ? static_cast<int>(reg.index) : -1;
    }
    if (reg.cls == codegen::RegClass::Gpr8) {
        if (reg.index < 4) return static_cast<int>(reg.index);
        if (reg.index < 8) return static_cast<int>(reg.index) - 4;
    }
    return -1;
}

bool same_register(const codegen::Reg& a, const codegen::Reg& b) {
    return a.cls == b.cls && a.index == b.index;
}

// `mov r,r` (any GPR width) preserves the whole register; the decoder sees a
// read+write, but for ABI entry liveness it is a no-op.
bool is_self_mov_noop(const DecodedInsn& insn, u8* clear_bits) {
    if (insn.op != Op::Mov || insn.operand_count != 2) return false;
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Reg ||
        !same_register(dst.reg, src.reg)) {
        return false;
    }
    const int index = gpr32_index_of(dst.reg);
    if (index < 0) return false;
    *clear_bits |= static_cast<u8>(1u << index);
    return true;
}

// `lea r,[r+0]` also preserves the register.
bool is_self_lea_noop(const DecodedInsn& insn, u8* clear_bits) {
    if (insn.op != Op::Lea || insn.operand_count < 2) return false;
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Mem) {
        return false;
    }
    const int dst_index = gpr32_index_of(dst.reg);
    if (dst_index < 0) return false;
    const MemOperand& mem = src.mem;
    if (!mem.has_base || mem.has_index) return false;
    if (gpr32_index_of(mem.base) != dst_index) return false;
    if (mem.disp != 0) return false;
    *clear_bits |= static_cast<u8>(1u << dst_index);
    return true;
}

// `mov r,r` / `lea r,[r+0]` for any GPR width: the instruction preserves the
// register and must not be treated as an ABI or memory-access fact. Align the
// accepted shape with lower.cpp's is_self_mov_noop_insn /
// is_self_lea_noop_insn: prefixed forms (lock/rep/segment override), 16-bit
// addressing and non-GPR32 bases are not self no-ops here.
bool is_self_gpr_noop(const DecodedInsn& insn) {
    if (insn.op != Op::Mov && insn.op != Op::Lea) return false;
    if (insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    u8 bits = 0;
    if (insn.op == Op::Mov) {
        return is_self_mov_noop(insn, &bits);
    }
    if (insn.operand_count < 2) return false;
    const Operand& src = insn.operands[1];
    if (src.kind != OperandKind::Mem ||
        src.mem.address_width_bits != 32 || !src.mem.has_base ||
        src.mem.base.cls != RegClass::Gpr32) {
        return false;
    }
    return is_self_lea_noop(insn, &bits);
}

// `xor r,r` / `sub r,r` / `sbb r,r` for any GPR width: the result is known
// (0 / -CF), so the old register value is not semantically read.
bool is_self_zeroing_read_clear(const DecodedInsn& insn, u8* read_clear) {
    if ((insn.op != Op::Xor && insn.op != Op::Sub &&
         insn.op != Op::Sbb) ||
        insn.operand_count != 2) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Reg ||
        !same_register(dst.reg, src.reg)) {
        return false;
    }
    const int index = gpr32_index_of(dst.reg);
    if (index < 0) return false;
    *read_clear |= static_cast<u8>(1u << index);
    return true;
}

// `or r,<all ones>` / `and r,0` for any GPR width: known result, no entry read.
bool is_constant_result_read_clear(const DecodedInsn& insn, u8* read_clear) {
    if ((insn.op != Op::Or && insn.op != Op::And) ||
        insn.operand_count != 2) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Imm) {
        return false;
    }
    const int index = gpr32_index_of(dst.reg);
    if (index < 0) return false;
    if (dst.width_bits != 8 && dst.width_bits != 16 && dst.width_bits != 32) {
        return false;
    }
    const u32 mask = dst.width_bits == 32
                         ? 0xFFFFFFFFu
                         : ((1u << dst.width_bits) - 1u);
    const u32 imm = static_cast<u32>(src.imm) & mask;
    const bool constant = (insn.op == Op::Or && imm == mask) ||
                          (insn.op == Op::And && imm == 0u);
    if (!constant) return false;
    *read_clear |= static_cast<u8>(1u << index);
    return true;
}

// Same-block explicit write scan for one call site and one register.
// `explicit_writes[j]` is the visible-operand write mask after no-op removal
// (CALL clobbers and hidden writes are not explicit writes).
bool same_block_write(const std::vector<DecodedInsn>& insns,
                      const std::vector<u8>& explicit_writes,
                      const std::set<guest_ea>& block_starts,
                      const FrameInfo& frame, std::size_t call_index,
                      u8 reg_mask, bool* upstream) {
    *upstream = false;
    for (std::size_t j = call_index; j-- > 0;) {
        const DecodedInsn& insn = insns[j];
        if (frame.has_prologue && j <= frame.prologue_last_index) {
            break;
        }
        if (insn.flow == FlowClass::Call) {
            break;  // a prior call clobbers ECX/EDX
        }
        if (insn.flow == FlowClass::Jump || insn.flow == FlowClass::Conditional ||
            insn.flow == FlowClass::Return ||
            insn.flow == FlowClass::Unsupported ||
            insn.flow == FlowClass::Trap) {
            break;
        }
        if ((explicit_writes[j] & reg_mask) != 0) {
            return true;
        }
        if (block_starts.count(insn.ea) != 0) {
            break;
        }
    }
    // Simple linear upstream fallback: ignore branch boundaries but still
    // stop at a call clobber or the recognized prologue. This is may-evidence,
    // not a must/CFG proof, and is only used to fill an unused entry register.
    for (std::size_t j = call_index; j-- > 0;) {
        const DecodedInsn& insn = insns[j];
        if (frame.has_prologue && j <= frame.prologue_last_index) {
            break;
        }
        if (insn.flow == FlowClass::Call) {
            break;
        }
        if ((explicit_writes[j] & reg_mask) != 0) {
            *upstream = true;
            return false;
        }
    }
    return false;
}

std::string_view trim_view(std::string_view text) {
    while (!text.empty() &&
           std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

bool parse_u32_text(std::string_view text, u32* out) {
    const std::string_view trimmed = trim_view(text);
    if (trimmed.empty()) {
        return false;
    }
    const std::string s(trimmed);
    char* end = nullptr;
    const unsigned long long value = std::strtoull(s.c_str(), &end, 0);
    if (end == nullptr || *end != '\0' || value > 0xFFFFFFFFull) {
        return false;
    }
    *out = static_cast<u32>(value);
    return true;
}

bool parse_bool_text(std::string_view text, bool* out) {
    std::string s(trim_view(text));
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s == "1" || s == "true" || s == "yes" || s == "y") {
        *out = true;
        return true;
    }
    if (s == "0" || s == "false" || s == "no" || s == "n") {
        *out = false;
        return true;
    }
    return false;
}

bool parse_stack_offsets(std::string_view text, std::vector<u32>* out,
                         std::string* error) {
    out->clear();
    const std::string_view trimmed = trim_view(text);
    if (trimmed.empty() || trimmed == "-" || trimmed == "none") {
        return true;
    }
    std::size_t begin = 0;
    while (begin <= trimmed.size()) {
        const std::size_t comma = trimmed.find(',', begin);
        const std::string_view piece =
            comma == std::string_view::npos
                ? trimmed.substr(begin)
                : trimmed.substr(begin, comma - begin);
        const std::string_view item = trim_view(piece);
        u32 value = 0;
        if (!parse_u32_text(item, &value)) {
            *error = "invalid stack offset: " + std::string(item);
            return false;
        }
        if (value % 4 != 0) {
            *error = "stack offset is not a multiple of 4: " + std::string(item);
            return false;
        }
        out->push_back(value);
        if (comma == std::string_view::npos) {
            break;
        }
        begin = comma + 1;
    }
    std::sort(out->begin(), out->end());
    out->erase(std::unique(out->begin(), out->end()), out->end());
    return true;
}

bool parse_return_kind(std::string_view text, ReturnKind* out) {
    std::string s(trim_view(text));
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (s == "unknown") {
        *out = ReturnKind::Unknown;
    } else if (s == "void") {
        *out = ReturnKind::Void;
    } else if (s == "u32") {
        *out = ReturnKind::U32;
    } else if (s == "u64") {
        *out = ReturnKind::U64;
    } else if (s == "double" || s == "x87") {
        // 80-bit x87 values degrade to 64-bit double; x87 is only a spelling.
        *out = ReturnKind::Double;
    } else {
        return false;
    }
    return true;
}

void apply_manual_return_kind(ManualAbiSignature* signature,
                              ReturnKind kind) {
    signature->return_kind = kind;
    if (kind == ReturnKind::Unknown) {
        // An explicit unknown record fails closed and cancels any earlier
        // group-level confirmation for this signature.
        signature->return_source = ReturnSource::Unconfirmed;
        signature->return_unconfirmed = true;
    } else {
        signature->return_source = ReturnSource::Manual;
        signature->return_unconfirmed = false;
    }
}

}  // namespace

const char* body_frame_name(BodyFrameKind frame) noexcept {
    switch (frame) {
        case BodyFrameKind::Unknown: return "unknown";
        case BodyFrameKind::Frameless: return "frameless";
        case BodyFrameKind::StandardEbp: return "std";
        case BodyFrameKind::EhEbp: return "eh";
        case BodyFrameKind::EhPartial: return "eh_partial";
    }
    return "unknown";
}

const char* body_reg_source_name(BodyRegSource source) noexcept {
    switch (source) {
        case BodyRegSource::None: return "none";
        case BodyRegSource::Body: return "body";
        case BodyRegSource::CallerSameBlock: return "caller_same_block";
        case BodyRegSource::CallerUpstream: return "caller_upstream";
        case BodyRegSource::Manual: return "manual";
        case BodyRegSource::Inherited: return "inherited";
    }
    return "none";
}

const char* return_kind_name(ReturnKind kind) noexcept {
    switch (kind) {
        case ReturnKind::Unknown: return "unknown";
        case ReturnKind::Void: return "void";
        case ReturnKind::U32: return "u32";
        case ReturnKind::U64: return "u64";
        case ReturnKind::Double: return "double";
    }
    return "unknown";
}

const char* return_source_name(ReturnSource source) noexcept {
    switch (source) {
        case ReturnSource::Unconfirmed: return "unconfirmed";
        case ReturnSource::Manual: return "manual";
        case ReturnSource::Inferred: return "inferred";
    }
    return "unconfirmed";
}

bool scan_body_function(
    const BodyInput& input, BodyFunctionScan* out, std::string* error,
    const std::map<guest_ea, CalleeX87Effect>* callee_x87_effects) {
    if (out == nullptr) {
        if (error != nullptr) *error = "null output";
        return false;
    }
    if (input.entry_ea == 0) {
        if (error != nullptr) *error = "entry EA is zero";
        return false;
    }
    if (input.ranges.empty()) {
        if (error != nullptr) *error = "no normal ranges";
        return false;
    }
    const guest_ea start = input.ranges.front().begin;
    if (start != input.entry_ea) {
        if (error != nullptr) {
            *error = "first normal range does not begin at the function entry";
        }
        return false;
    }
    const guest_ea hull_base =
        input.hull_base_ea == 0 ? input.entry_ea : input.hull_base_ea;
    const guest_ea hull_end =
        hull_base + static_cast<guest_ea>(input.hull.size());
    for (const CodeRange& range : input.ranges) {
        if (range.end <= range.begin || range.begin < hull_base ||
            range.end > hull_end) {
            if (error != nullptr) {
                *error = "normal range is outside the supplied hull";
            }
            return false;
        }
    }

    std::vector<DecodedInsn> insns;
    insns.reserve(input.hull.size());
    u32 decode_failures = 0;
    u32 unsupported_control_flow_count = 0;
    for (const CodeRange& range : input.ranges) {
        guest_ea ea = range.begin;
        while (ea < range.end) {
            const std::size_t offset =
                static_cast<std::size_t>(ea - hull_base);
            const std::size_t available = std::min(
                static_cast<std::size_t>(range.end - ea),
                input.hull.size() - offset);
            if (available == 0) {
                ++decode_failures;
                break;
            }
            const DecodeResult decoded = decode_instruction(
                std::span<const u8>(input.hull.data() + offset, available), ea);
            if (!decoded.ok() || decoded.insn->length == 0) {
                ++decode_failures;
                break;
            }
            if (decoded.insn->flow == FlowClass::Unsupported) {
                ++unsupported_control_flow_count;
            }
            const u8 length = decoded.insn->length;
            insns.push_back(*decoded.insn);
            ea += length;
        }
    }

    const FrameInfo frame = detect_frame(insns);
    bool has_sub_esp = false;
    for (const DecodedInsn& insn : insns) {
        if (is_sub_esp_imm(insn)) {
            has_sub_esp = true;
            break;
        }
    }

    std::map<guest_ea, std::size_t> index_by_ea;
    for (std::size_t i = 0; i < insns.size(); ++i) {
        index_by_ea[insns[i].ea] = i;
    }
    // Match switch facts to the decoded indirect jump instruction and require
    // every case target to be a decoded instruction in this body. Unmatched
    // facts leave the legacy fail-closed indirect-jump behavior untouched.
    std::map<std::size_t, std::vector<const codegen::SwitchTableFact*>>
        matched_switches;
    for (const codegen::SwitchTableFact& fact : input.switch_tables) {
        if (fact.shape != codegen::SwitchShape::DirectDword &&
            fact.shape != codegen::SwitchShape::ByteMappedDword) {
            continue;
        }
        const auto site_it = index_by_ea.find(fact.site_ea);
        if (site_it == index_by_ea.end()) continue;
        const DecodedInsn& insn = insns[site_it->second];
        if (insn.op != Op::Jmp || insn.flow != FlowClass::Jump ||
            insn.branch != BranchKind::IndirectMem ||
            insn.operand_count != 1 || insn.legacy_prefix_count != 0 ||
            insn.rep != 0 || insn.lock ||
            insn.seg_override != SegOverride::None ||
            insn.operand_size_override || insn.address_size_override ||
            insn.has_other_prefix ||
            insn.encoding != InstructionEncoding::Legacy ||
            insn.address_width_bits != 32 ||
            insn.operands[0].kind != OperandKind::Mem ||
            insn.operands[0].width_bits != 32) {
            continue;
        }
        const MemOperand& mem = insn.operands[0].mem;
        if (mem.address_width_bits != 32 || mem.has_base ||
            !mem.has_index || mem.index.cls != RegClass::Gpr32 ||
            mem.index.index != fact.index_reg ||
            (mem.scale == 0 ? 1 : mem.scale) != 4 || !mem.has_disp ||
            mem.disp < 0 ||
            mem.disp > static_cast<std::int64_t>(0xFFFFFFFFull) ||
            static_cast<guest_ea>(mem.disp) != fact.table_ea ||
            fact.cases.empty()) {
            continue;
        }
        bool targets_decoded = true;
        for (const codegen::SwitchCaseFact& row : fact.cases) {
            if (index_by_ea.find(row.target_ea) == index_by_ea.end()) {
                targets_decoded = false;
                break;
            }
        }
        if (!targets_decoded) continue;
        matched_switches[site_it->second].push_back(&fact);
    }

    std::set<guest_ea> block_starts;
    block_starts.insert(input.entry_ea);
    for (const auto& [insn_index, facts] : matched_switches) {
        (void)insn_index;
        for (const codegen::SwitchTableFact* fact : facts) {
            for (const codegen::SwitchCaseFact& row : fact->cases) {
                block_starts.insert(row.target_ea);
            }
        }
    }
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const DecodedInsn& insn = insns[i];
        if ((insn.flow == FlowClass::Conditional ||
             insn.flow == FlowClass::Jump) &&
            insn.branch_target.has_value()) {
            block_starts.insert(*insn.branch_target);
        }
        if (i + 1 < insns.size() &&
            (insn.flow == FlowClass::Conditional ||
             insn.flow == FlowClass::Jump || insn.flow == FlowClass::Return ||
             insn.flow == FlowClass::Unsupported ||
             insn.flow == FlowClass::Trap)) {
            block_starts.insert(insns[i + 1].ea);
        }
    }

    BodyAbiFacts facts;
    facts.frame = frame.kind;
    facts.frame_recognized =
        frame.kind == BodyFrameKind::StandardEbp ||
        frame.kind == BodyFrameKind::EhEbp;
    facts.eh_plain_prologue = frame.eh_plain_prologue;
    facts.fuzzy_sp_aligned = frame.fuzzy_sp_aligned;
    facts.decode_failed = decode_failures != 0;
    facts.decode_failures = decode_failures;
    facts.decoded_insns = static_cast<u32>(insns.size());
    facts.unsupported_control_flow_count = unsupported_control_flow_count;

    // Build a small instruction CFG from decoded control flow. It is shared by
    // the frameless entry-ESP depth scan below and by the backward liveness
    // pass later.
    const auto next_contiguous = [&](std::size_t i) -> std::size_t {
        if (i + 1 >= insns.size()) return static_cast<std::size_t>(-1);
        if (insns[i + 1].ea !=
            static_cast<guest_ea>(insns[i].ea + insns[i].length)) {
            return static_cast<std::size_t>(-1);
        }
        return i + 1;
    };
    std::vector<std::vector<std::size_t>> successors(insns.size());
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const DecodedInsn& insn = insns[i];
        const auto add_edge = [&](std::size_t target) {
            if (target != static_cast<std::size_t>(-1)) {
                successors[i].push_back(target);
            }
        };
        switch (insn.flow) {
            case FlowClass::None:
            case FlowClass::Call:
                add_edge(next_contiguous(i));
                break;
            case FlowClass::Jump:
                if (insn.branch == BranchKind::Direct &&
                    insn.branch_target.has_value()) {
                    const auto target = index_by_ea.find(*insn.branch_target);
                    if (target != index_by_ea.end()) add_edge(target->second);
                } else if (insn.branch == BranchKind::IndirectMem) {
                    const auto matched = matched_switches.find(i);
                    if (matched != matched_switches.end()) {
                        for (const codegen::SwitchTableFact* fact :
                             matched->second) {
                            for (const codegen::SwitchCaseFact& row :
                                 fact->cases) {
                                const auto target =
                                    index_by_ea.find(row.target_ea);
                                if (target != index_by_ea.end()) {
                                    add_edge(target->second);
                                }
                            }
                        }
                    }
                }
                break;
            case FlowClass::Conditional: {
                add_edge(next_contiguous(i));
                if (insn.branch == BranchKind::Direct &&
                    insn.branch_target.has_value()) {
                    const auto target = index_by_ea.find(*insn.branch_target);
                    if (target != index_by_ea.end()) add_edge(target->second);
                }
                break;
            }
            case FlowClass::Return:
            case FlowClass::Unsupported:
            case FlowClass::Trap:
                break;
        }
    }

    // Static reachability from the entry. Calls only fall through here: a
    // call target inside the same function extent is not a CFG successor.
    // That matters for MSVC SEH/EH bodies, whose exception funclets and
    // local epilogue blocks decode as rets that never return to this
    // function's caller. Cleanup/ret-imm facts must only come from ret sites
    // the entry path can actually reach.
    std::vector<bool> reachable(insns.size(), false);
    {
        std::vector<std::size_t> work;
        if (!insns.empty()) {
            reachable[0] = true;
            work.push_back(0);
        }
        while (!work.empty()) {
            const std::size_t i = work.back();
            work.pop_back();
            for (const std::size_t succ : successors[i]) {
                if (succ < insns.size() && !reachable[succ]) {
                    reachable[succ] = true;
                    work.push_back(succ);
                }
            }
        }
    }
    // The reachability closure is only trustworthy when every branch target
    // is a static direct target. An indirect jump (e.g. a switch table the
    // CFG does not resolve) may reach any decoded block, so keep the old
    // all-decoded-rets fail-closed rule for those bodies.
    bool cfg_closed = facts.unsupported_control_flow_count == 0;
    for (std::size_t insn_index = 0; insn_index < insns.size();
         ++insn_index) {
        const DecodedInsn& insn = insns[insn_index];
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            (insn.branch != BranchKind::Direct ||
             !insn.branch_target.has_value())) {
            if (insn.flow == FlowClass::Jump &&
                insn.branch == BranchKind::IndirectMem &&
                matched_switches.find(insn_index) != matched_switches.end()) {
                continue;
            }
            cfg_closed = false;
            break;
        }
    }

    // ---- Entry-ESP depth (D = ESP - entry ESP), body scan side ----
    // A frameless function's [esp+disp] access can be an entry stack argument
    // when the CFG proves D at that program point and the normalized entry
    // slot (disp + D - 4) is a plain 32-bit base-ESP access. First cut: only
    // call-free bodies are inferred (this layer has no callee cleanup ABI);
    // any call in a frameless body with ESP access stays unresolved.
    // The same CFG depth proof is also computed for StandardEbp/EhEbp bodies
    // (call-free only): it proves ESP == entry ESP at a tail `jmp` for the
    // entry-stack-intact thunk fact below. It does not enable the frameless
    // [esp+disp] argument mapping for those frames.
    std::vector<std::int64_t> esp_delta_before(insns.size(), 0);
    std::vector<bool> esp_depth_known(insns.size(), false);
    bool esp_depth_usable = false;
    const bool frameless_frame = frame.kind == BodyFrameKind::Frameless;
    const bool entry_stack_frame =
        frame.kind == BodyFrameKind::StandardEbp ||
        frame.kind == BodyFrameKind::EhEbp;
    bool esp_scan_has_call = false;
    if (frameless_frame || entry_stack_frame) {
        for (const DecodedInsn& insn : insns) {
            if (insn.flow == FlowClass::Call) esp_scan_has_call = true;
        }
        if (frameless_frame) {
            bool has_esp_access = false;
            for (const DecodedInsn& insn : insns) {
                if (is_self_gpr_noop(insn)) continue;
                for (u8 k = 0; k < insn.operand_count; ++k) {
                    const Operand& operand = insn.operands[k];
                    if (operand.kind != OperandKind::Mem) continue;
                    const MemOperand& mem = operand.mem;
                    if (mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                        mem.base.index == static_cast<u8>(Gpr32::Esp)) {
                        has_esp_access = true;
                    }
                }
            }
            if (esp_scan_has_call) {
                if (has_esp_access) facts.esp_memory_unresolved = true;
            } else {
                esp_depth_usable = true;
            }
        } else if (!esp_scan_has_call) {
            esp_depth_usable = true;
        }
    }
    if (esp_depth_usable) {
            // lattice: 0 = bottom (no value seen yet), 1 = known delta,
            // 2 = top (conflict / unknown). Bottom lets a loop header start
            // from its entry edge; top is absorbing and fail-closed.
            struct EspState {
                int kind = 0;
                std::int64_t delta = 0;
            };
            const auto known_state = [](std::int64_t delta) {
                EspState s;
                s.kind = 1;
                s.delta = delta;
                return s;
            };
            const auto top_state = []() {
                EspState s;
                s.kind = 2;
                return s;
            };
            const auto meet_state = [](const EspState& a, const EspState& b) {
                if (a.kind == 0) return b;
                if (b.kind == 0) return a;
                if (a.kind == 2 || b.kind == 2) return EspState{2, 0};
                if (a.delta == b.delta) return a;
                return EspState{2, 0};
            };
            const auto same_state = [](const EspState& a, const EspState& b) {
                return a.kind == b.kind &&
                       (a.kind != 1 || a.delta == b.delta);
            };
            // stack_width_bits is the stack-pointer width, not the push/pop
            // operand width. 16-bit `push ax` / `pop ax` (66 prefix) in
            // 32-bit code must not be charged 4 bytes: any non-32-bit
            // push/pop leaves the depth unknown. A 32-bit `push imm8` is
            // sign-extended and still moves ESP by 4.
            const auto stack_bytes = [](const DecodedInsn& insn,
                                        std::int64_t* bytes) -> bool {
                if (insn.stack_width_bits != 0 &&
                    insn.stack_width_bits != 32) {
                    return false;
                }
                if (insn.operand_width_bits != 32) return false;
                if (insn.operand_count != 1) return false;
                const Operand& op = insn.operands[0];
                if (insn.op == Op::Push) {
                    const bool plain32 = op.width_bits == 32;
                    const bool imm8 = op.kind == OperandKind::Imm &&
                                      op.width_bits == 8;
                    if (!plain32 && !imm8) return false;
                    *bytes = 4;
                    return true;
                }
                if (insn.op == Op::Pop) {
                    if (op.width_bits != 32) return false;
                    *bytes = 4;
                    return true;
                }
                return false;
            };
            const auto mem_uses_esp = [](const Operand& operand) {
                if (operand.kind != OperandKind::Mem) return false;
                const MemOperand& mem = operand.mem;
                const bool base_esp =
                    mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                    mem.base.index == static_cast<u8>(Gpr32::Esp);
                const bool index_esp =
                    mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                    mem.index.index == static_cast<u8>(Gpr32::Esp);
                return base_esp || index_esp;
            };
            const auto plain_sub_add_esp =
                [](const DecodedInsn& insn, std::int64_t* delta) {
                    if ((insn.op != Op::Sub && insn.op != Op::Add) ||
                        insn.operand_count != 2) {
                        return false;
                    }
                    Gpr32 dst = Gpr32::Eax;
                    if (!is_gpr32(insn.operands[0], &dst) ||
                        dst != Gpr32::Esp ||
                        insn.operands[1].kind != OperandKind::Imm) {
                        return false;
                    }
                    std::int64_t bytes = static_cast<std::int64_t>(
                        static_cast<std::int32_t>(static_cast<u32>(
                            insn.operands[1].imm)));
                    // D = ESP - entry ESP: `sub esp, imm` lowers D, `add esp,
                    // imm` raises it (same sign convention as lower.cpp's
                    // esp_imm_delta(), which is negated at the use site).
                    if (insn.op == Op::Sub) bytes = -bytes;
                    *delta = bytes;
                    return true;
                };
            const auto unmodeled_stack = [](const DecodedInsn& insn) {
                const std::string& m = insn.mnemonic;
                return m == "pushad" || m == "pushal" || m == "pusha" ||
                       m == "popad" || m == "popal" || m == "popa" ||
                       m == "pushfd" || m == "pushf" || m == "popfd" ||
                       m == "popf" || m == "enter" || m == "iret" ||
                       m == "iretd" || m == "iretq" || m == "retf" ||
                       m == "retfq";
            };
            const auto self_noop = [](const DecodedInsn& insn) {
                return is_self_gpr_noop(insn);
            };
            const auto transfer = [&](std::size_t idx, EspState state) {
                const DecodedInsn& insn = insns[idx];
                if (state.kind != 1) return state;
                switch (insn.op) {
                    case Op::Push: {
                        std::int64_t bytes = 0;
                        if (!stack_bytes(insn, &bytes)) return top_state();
                        state.delta -= bytes;
                        return state;
                    }
                    case Op::Pop: {
                        if (insn.operand_count == 1 &&
                            insn.operands[0].kind == OperandKind::Reg &&
                            (insn.operands[0].reg.cls == RegClass::Gpr32 ||
                             insn.operands[0].reg.cls == RegClass::Gpr16) &&
                            insn.operands[0].reg.index ==
                                static_cast<u8>(Gpr32::Esp)) {
                            // pop esp / pop sp assigns a new stack pointer.
                            return top_state();
                        }
                        if (insn.operand_count == 1 &&
                            mem_uses_esp(insn.operands[0])) {
                            return top_state();
                        }
                        std::int64_t bytes = 0;
                        if (!stack_bytes(insn, &bytes)) return top_state();
                        state.delta += bytes;
                        return state;
                    }
                    case Op::Leave:
                        return top_state();
                    default:
                        break;
                }
                if (unmodeled_stack(insn)) return top_state();
                if (self_noop(insn)) return state;
                std::int64_t adjust = 0;
                if (plain_sub_add_esp(insn, &adjust)) {
                    state.delta += adjust;
                    return state;
                }
                for (u8 k = 0; k < insn.operand_count; ++k) {
                    const Operand& op = insn.operands[k];
                    if (op.kind != OperandKind::Reg || !op.write) continue;
                    if (op.reg.cls != RegClass::Gpr32 &&
                        op.reg.cls != RegClass::Gpr16) {
                        continue;
                    }
                    if (op.reg.index == static_cast<u8>(Gpr32::Esp)) {
                        return top_state();
                    }
                }
                return state;
            };
            std::vector<std::vector<std::size_t>> esps_preds(insns.size());
            for (std::size_t i = 0; i < insns.size(); ++i) {
                for (const std::size_t succ : successors[i]) {
                    if (succ < insns.size()) esps_preds[succ].push_back(i);
                }
            }
            std::vector<EspState> depth_in(insns.size());
            std::vector<EspState> depth_out(insns.size());
            bool changed = true;
            std::size_t iterations = 0;
            bool converged = false;
            while (changed) {
                if (iterations++ > insns.size() * 8u + 64u) break;
                changed = false;
                for (std::size_t i = 0; i < insns.size(); ++i) {
                    EspState s;
                    if (i == 0) s = known_state(0);
                    for (const std::size_t pred : esps_preds[i]) {
                        s = meet_state(s, depth_out[pred]);
                    }
                    if (!same_state(s, depth_in[i])) {
                        depth_in[i] = s;
                        changed = true;
                    }
                    const EspState o = transfer(i, s);
                    if (!same_state(o, depth_out[i])) {
                        depth_out[i] = o;
                        changed = true;
                    }
                }
                converged = !changed;
            }
            if (!converged) {
                esp_depth_usable = false;
            } else {
                for (std::size_t i = 0; i < insns.size(); ++i) {
                    esp_delta_before[i] = depth_in[i].delta;
                    bool known = depth_in[i].kind == 1;
                    if (known && insns[i].op == Op::Pop &&
                        insns[i].operand_count == 1 &&
                        mem_uses_esp(insns[i].operands[0])) {
                        // POP's destination EA is evaluated after the
                        // increment: the pre-POP depth must not be used.
                        known = false;
                    }
                    esp_depth_known[i] = known;
                }
            }
        }

    std::array<std::size_t, 8> last_pop_index;
    last_pop_index.fill(static_cast<std::size_t>(-1));
    for (std::size_t i = 0; i < insns.size(); ++i) {
        Gpr32 reg = Gpr32::Eax;
        if (insns[i].op == Op::Pop && insns[i].operand_count == 1 &&
            is_gpr32(insns[i].operands[0], &reg)) {
            last_pop_index[static_cast<std::size_t>(reg)] = i;
        }
    }

    std::vector<u8> use_masks(insns.size(), 0);
    std::vector<u8> use_masks_no_ret(insns.size(), 0);
    std::vector<u8> def_masks(insns.size(), 0);
    std::vector<u8> explicit_write_masks(insns.size(), 0);
    struct StackAccess {
        u32 byte_off = 0;
        u32 width_bits = 0;
    };
    std::vector<StackAccess> stack_accesses;
    // Full 32-bit definitions used by must-defined/shape analyses. Unlike
    // def_masks (which include CALL clobbers for liveness), a CALL never
    // defines EAX/EDX here; 8/16-bit partial writes never count as definitions.
    std::vector<u8> full32_def_masks(insns.size(), 0);
    std::map<u32, BodyStackArg> stack_map;
    bool ret_invalid = false;
    std::set<u16> ret_imms;

    for (std::size_t i = 0; i < insns.size(); ++i) {
        const DecodedInsn& insn = insns[i];
        // `lea esp,[esp]` / `mov esp,esp` (and the other register
        // self-no-ops) are not memory accesses and contribute no ESP fact.
        const bool esp_self_noop = is_self_gpr_noop(insn);

        for (u8 operand_index = 0; operand_index < insn.operand_count;
             ++operand_index) {
            const Operand& operand = insn.operands[operand_index];
            if (operand.kind != OperandKind::Mem) {
                continue;
            }
            const MemOperand& mem = operand.mem;
            const bool base_esp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == static_cast<u8>(Gpr32::Esp);
            if (base_esp && !esp_self_noop) {
                facts.has_esp_memory_access = true;
            }
            const auto record_arg = [&](u32 aligned, u32 byte_in_slot) {
                if (byte_in_slot != 0) {
                    facts.unaligned_stack_arg = true;
                }
                BodyStackArg& arg = stack_map[aligned];
                arg.stack_off = aligned;
                arg.ebp_disp = 8u + aligned;
                arg.read = arg.read || operand.read;
                arg.write = arg.write || operand.write;
                arg.address_taken = arg.address_taken || insn.op == Op::Lea;
                if (operand.width_bits > arg.width_bits) {
                    arg.width_bits = operand.width_bits;
                }
                // A stack argument is one 4-byte slot. An 8/16-bit access
                // wholly inside that slot is a valid observation of the slot,
                // not evidence that the parameter is narrower (or wider) than
                // a dword. A 64-bit access aligned to a dword boundary may
                // occupy two complete dword slots; overlapping accesses in
                // that 8-byte interval are rejected below. Other >32-bit,
                // unaligned, unknown-width, or slot-crossing accesses stay
                // fail-closed.
                const bool aligned_wide64 =
                    operand.width_bits == 64 && byte_in_slot == 0;
                const bool known_slot_access =
                    operand.width_bits == 8 || operand.width_bits == 16 ||
                    operand.width_bits == 32 || aligned_wide64;
                const u32 access_bytes = operand.width_bits / 8u;
                if (!known_slot_access ||
                    (!aligned_wide64 && byte_in_slot + access_bytes > 4u)) {
                    arg.width_unconfirmed = true;
                }
                stack_accesses.push_back(
                    {aligned + byte_in_slot, operand.width_bits});
                if (operand.width_bits > 32) {
                    facts.wide_stack_arg = true;
                }
                if (insn.fp_or_vector) {
                    facts.fp_stack_arg = true;
                    // A FP/vector stack access wholly inside one 4-byte slot
                    // (including a 16-bit fnstcw/fldcw word access at an even
                    // sub-offset) observes that dword slot; only >32-bit
                    // accesses and slot-crossing accesses stay fail-closed.
                    // An aligned 64-bit access spans two complete dword slots
                    // and is confirmed once its 8-byte interval has no
                    // conflicting/overlapping access.
                    if ((operand.width_bits > 32 && !aligned_wide64) ||
                        (!aligned_wide64 && byte_in_slot + access_bytes > 4u)) {
                        facts.fp_stack_arg_unconfirmed = true;
                    }
                }
            };
            if (frame.kind == BodyFrameKind::Frameless && base_esp) {
                if (esp_self_noop) continue;
                // Entry stack argument only: a plain base-ESP access whose
                // CFG-proven D normalizes to rel >= 4. Everything else
                // (LEA, index, segment, unknown depth) stays unresolved and
                // keeps the old frameless_esp refusal. A known rel < 4 window
                // (local/outgoing stack slot) is neither an entry stack arg
                // nor a signature blocker; the emitter still keeps it as an
                // esp_relative manual spot, so it must not set the unresolved
                // flag that refuses ABI generation.
                if (!esp_depth_usable || !esp_depth_known[i] ||
                    mem.has_index || mem.address_width_bits != 32 ||
                    insn.op == Op::Lea ||
                    insn.seg_override != SegOverride::None ||
                    mem.segment == SegOverride::Fs ||
                    mem.segment == SegOverride::Gs) {
                    facts.esp_memory_unresolved = true;
                    continue;
                }
                const std::int64_t rel =
                    mem.disp + esp_delta_before[i];
                if (rel < 4) {
                    continue;
                }
                if (rel - 4 > 0x7FFFFFFFll) {
                    facts.esp_memory_unresolved = true;
                    continue;
                }
                const u32 offset = static_cast<u32>(rel - 4);
                record_arg((offset / 4u) * 4u, offset % 4u);
                continue;
            }
            if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                  (mem.base.index == static_cast<u8>(Gpr32::Ebp) ||
                   (frame.fuzzy_sp_aligned &&
                    i > frame.fuzzy_sp_ebp_setup_index &&
                    mem.base.index == static_cast<u8>(Gpr32::Ebx))))) {
                continue;
            }
            if (mem.has_index) {
                if (mem.disp >= 8) {
                    facts.indexed_stack_arg = true;
                }
                continue;
            }
            if (mem.disp < 8) {
                continue;  // locals, saved EBP, return address
            }
            const std::int64_t relative = mem.disp - 8;
            if (relative > 0x7FFFFFFFll) {
                facts.indexed_stack_arg = true;
                continue;
            }
            const u32 offset = static_cast<u32>(relative);
            record_arg((offset / 4u) * 4u, offset % 4u);
        }

        u8 read_mask = insn.gpr_read_mask;
        u8 write_mask = insn.gpr_write_mask;
        u8 visible_write_mask = insn.visible_gpr_write_mask;

        // No-op preserve idioms (any instruction position, any GPR width).
        u8 noop_bits = 0;
        is_self_mov_noop(insn, &noop_bits);
        is_self_lea_noop(insn, &noop_bits);
        if (noop_bits != 0) {
            read_mask &= static_cast<u8>(~noop_bits);
            write_mask &= static_cast<u8>(~noop_bits);
            visible_write_mask &= static_cast<u8>(~noop_bits);
        }

        // Zeroing / constant-result idioms for any GPR width: the old value is
        // not semantically read (8/16-bit writes still leave a definition).
        u8 read_clear = 0;
        is_self_zeroing_read_clear(insn, &read_clear);
        is_constant_result_read_clear(insn, &read_clear);
        if (read_clear != 0) {
            read_mask &= static_cast<u8>(~read_clear);
        }

        u8 full32_def = 0;
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind == OperandKind::Reg && op.write &&
                op.reg.cls == RegClass::Gpr32 && op.width_bits == 32 &&
                op.reg.index < 8) {
                full32_def |= static_cast<u8>(1u << op.reg.index);
            }
        }
        if (insn.operand_width_bits == 32) {
            switch (insn.op) {
                case Op::Mul:
                case Op::Div:
                case Op::Idv:
                    full32_def |= static_cast<u8>(kBitEax | kBitEdx);
                    break;
                case Op::Imul:
                    if (insn.operand_count <= 1) {
                        full32_def |= static_cast<u8>(kBitEax | kBitEdx);
                    }
                    break;
                case Op::Cdq:
                    full32_def |= kBitEdx;
                    break;
                default:
                    break;
            }
        }
        full32_def &= static_cast<u8>(~noop_bits);
        full32_def_masks[i] = full32_def;

        if (frame.fuzzy_sp_aligned && i <= frame.fuzzy_sp_ebp_setup_index) {
            // Exclude prologue `push ebx`, `mov ebx, esp`, and CRT dummy
            // `push ecx; push ecx` alignment slots from live-in parameter
            // inference.
            read_mask &= static_cast<u8>(~(kBitEbx | kBitEcx));
            if (is_mov_ebx_esp(insn)) {
                write_mask |= kBitEbx;
            }
        }

        if (insn.op == Op::Push && insn.operand_count == 1) {
            Gpr32 reg = Gpr32::Eax;
            if (is_gpr32(insn.operands[0], &reg) &&
                (reg == Gpr32::Ebx || reg == Gpr32::Esi ||
                 reg == Gpr32::Edi || reg == Gpr32::Ebp)) {
                // Exclude recognized prologue saves and pushes paired with a
                // later pop of the same register. A push with no later pop is
                // a body read (e.g. a call argument) and can still be a
                // register parameter.
                const bool prologue_save =
                    frame.has_prologue && i <= frame.prologue_last_index;
                const bool paired_save =
                    last_pop_index[static_cast<std::size_t>(reg)] > i;
                if (prologue_save || paired_save) {
                    read_mask &= static_cast<u8>(~kGprBit(reg));
                }
            }
            if (reg == Gpr32::Ecx &&
                frame.kind == BodyFrameKind::StandardEbp && !has_sub_esp) {
                const bool next_is_call =
                    i + 1 < insns.size() &&
                    insns[i + 1].flow == FlowClass::Call;
                if (!next_is_call) {
                    facts.ecx_push_dummy_excluded = true;
                    read_mask &= static_cast<u8>(~kBitEcx);
                }
            }
        }
        if (insn.flow == FlowClass::Call) {
            const bool eh_prolog3_call =
                frame.has_prologue && frame.kind == BodyFrameKind::EhEbp &&
                i == frame.prologue_last_index &&
                insn.branch == BranchKind::Direct &&
                insn.branch_target.has_value() &&
                is_eh_prolog3_helper_ea(*insn.branch_target);
            write_mask |= eh_prolog3_call
                              ? kBitEax
                              : static_cast<u8>(kBitEax | kBitEcx | kBitEdx);
        }
        use_masks_no_ret[i] = static_cast<u8>(read_mask & kTrackMask);
        if (insn.op == Op::Ret) {
            // `ret` consumes the EAX return value (EAX only: EDX may be
            // caller-local and is never an implicit ret use).
            read_mask |= kBitEax;
        }

        use_masks[i] = static_cast<u8>(read_mask & kTrackMask);
        def_masks[i] = static_cast<u8>(write_mask & kTrackMask);
        explicit_write_masks[i] =
            static_cast<u8>(visible_write_mask & kTrackMask);

        if (insn.op == Op::Ret) {
            ++facts.ret_count;
            // Only a reachable ret can return to this function's caller.
            // Unreachable rets are dead code, EH funclets reached through
            // handler tables/data, or a local epilogue block invoked by an
            // internal `call`; none of them owns the caller's stack cleanup.
            if (!reachable[i] && cfg_closed) {
                continue;
            }
            if (insn.operand_count == 0) {
                ret_imms.insert(0);
            } else if (insn.operand_count == 1 &&
                       insn.operands[0].kind == OperandKind::Imm &&
                       insn.operands[0].width_bits == 16) {
                ret_imms.insert(
                    static_cast<u16>(insn.operands[0].imm & 0xFFFFu));
            } else {
                ret_invalid = true;
            }
        }
    }

    // Tail/ESP-tail shape facts used by the all-functions lifecycle.
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const DecodedInsn& insn = insns[i];
        if (insn.flow == FlowClass::Call &&
            (insn.branch == BranchKind::IndirectReg ||
             insn.branch == BranchKind::IndirectMem)) {
            ++facts.indirect_call_count;
        }
        if (insn.flow == FlowClass::Jump) {
            if (insn.branch == BranchKind::Direct &&
                insn.branch_target.has_value()) {
                facts.direct_jump_targets.push_back(*insn.branch_target);
            } else if (insn.branch == BranchKind::IndirectReg ||
                       insn.branch == BranchKind::IndirectMem) {
                facts.has_indirect_jump = true;
            }
        }
        if (insn.op == Op::Sub && insn.operand_count >= 2 &&
            insn.operands[0].kind == OperandKind::Mem &&
            insn.operands[0].mem.has_base &&
            insn.operands[0].mem.base.cls == RegClass::Gpr32 &&
            insn.operands[0].mem.base.index ==
                static_cast<u8>(Gpr32::Esp) &&
            !insn.operands[0].mem.has_index &&
            insn.operands[1].kind == OperandKind::Imm &&
            i + 1 < insns.size() &&
            insns[i + 1].flow == FlowClass::Jump &&
            insns[i + 1].branch == BranchKind::Direct &&
            insns[i + 1].branch_target.has_value()) {
            facts.esp_tail_pattern = true;
            facts.esp_tail_target = *insns[i + 1].branch_target;
        }
    }
    std::sort(facts.direct_jump_targets.begin(),
              facts.direct_jump_targets.end());
    facts.direct_jump_targets.erase(
        std::unique(facts.direct_jump_targets.begin(),
                    facts.direct_jump_targets.end()),
        facts.direct_jump_targets.end());

    // Backward liveness over the tracked GPRs (CFG built above). Entry live-in
    // is the use set of the entry instruction, not a linear text-order guess:
    // a write on one branch must not hide a read on another branch/loop path.
    std::vector<u8> live_in(insns.size(), 0);
    std::vector<u8> live_in_no_ret(insns.size(), 0);
    bool liveness_changed = true;
    std::size_t liveness_iterations = 0;
    while (liveness_changed) {
        liveness_changed = false;
        if (++liveness_iterations > 100000) {
            facts.liveness_unknown = true;
            break;
        }
        for (std::size_t i = insns.size(); i-- > 0;) {
            u8 live_out = 0;
            u8 live_out_no_ret = 0;
            for (const std::size_t succ : successors[i]) {
                live_out = static_cast<u8>(live_out | live_in[succ]);
                live_out_no_ret =
                    static_cast<u8>(live_out_no_ret | live_in_no_ret[succ]);
            }
            const u8 in = static_cast<u8>(
                use_masks[i] | (live_out & static_cast<u8>(~def_masks[i])));
            const u8 in_no_ret = static_cast<u8>(
                use_masks_no_ret[i] |
                (live_out_no_ret & static_cast<u8>(~def_masks[i])));
            if (in != live_in[i]) {
                live_in[i] = in;
                liveness_changed = true;
            }
            if (in_no_ret != live_in_no_ret[i]) {
                live_in_no_ret[i] = in_no_ret;
                liveness_changed = true;
            }
        }
    }
    const u8 entry_live = live_in.empty() ? 0 : live_in[0];
    const u8 entry_live_no_ret =
        live_in_no_ret.empty() ? 0 : live_in_no_ret[0];
    // Block-level GPR live_in via abi/gpr_liveness.{h,cpp} using the already
    // excluded per-insn (use_masks, use_masks_no_ret, def_masks) so prologue
    // callee-save pushes and other cleared bits stay excluded.
    u8 block_entry_live = 0;
    u8 block_entry_live_no_ret = 0;
    if (!insns.empty()) {
        std::vector<std::size_t> block_id(insns.size(), 0);
        std::vector<std::pair<std::size_t, std::size_t>> block_ranges;
        std::size_t cur_begin = 0;
        for (std::size_t i = 0; i < insns.size(); ++i) {
            if (i != 0 && block_starts.count(insns[i].ea) != 0) {
                block_ranges.emplace_back(cur_begin, i);
                cur_begin = i;
            }
            block_id[i] = block_ranges.size();
        }
        block_ranges.emplace_back(cur_begin, insns.size());

        std::vector<GprBlockSummary> gpr_blocks;
        std::vector<GprBlockSummary> gpr_blocks_no_ret;
        gpr_blocks.reserve(block_ranges.size());
        gpr_blocks_no_ret.reserve(block_ranges.size());
        for (const auto& [b_begin, b_end] : block_ranges) {
            GprBlockSummary summary;
            GprBlockSummary summary_no_ret;
            u8 block_def = 0;
            for (std::size_t i = b_begin; i < b_end; ++i) {
                const u8 not_def = static_cast<u8>(~block_def);
                summary.use = static_cast<u8>(summary.use | (use_masks[i] & not_def));
                summary_no_ret.use = static_cast<u8>(
                    summary_no_ret.use | (use_masks_no_ret[i] & not_def));
                block_def = static_cast<u8>(block_def | def_masks[i]);
            }
            summary.def = block_def;
            summary_no_ret.def = block_def;
            if (b_end > b_begin) {
                const std::size_t last = b_end - 1;
                const std::size_t self_block = block_id[last];
                for (const std::size_t succ : successors[last]) {
                    if (succ < insns.size() && block_id[succ] != self_block) {
                        summary.succs.push_back(block_id[succ]);
                        summary_no_ret.succs.push_back(block_id[succ]);
                    }
                }
            }
            gpr_blocks.push_back(std::move(summary));
            gpr_blocks_no_ret.push_back(std::move(summary_no_ret));
        }
        block_entry_live =
            static_cast<u8>(compute_entry_live_in(gpr_blocks, 0) & kTrackMask);
        block_entry_live_no_ret = static_cast<u8>(
            compute_entry_live_in(gpr_blocks_no_ret, 0) & kTrackMask);
    }
    const u8 merged_live = static_cast<u8>(entry_live | block_entry_live);
    const u8 merged_live_no_ret =
        static_cast<u8>(entry_live_no_ret | block_entry_live_no_ret);
    facts.eax_param = (merged_live_no_ret & kBitEax) != 0;
    facts.ecx_param = (merged_live & kBitEcx) != 0;
    facts.edx_param = (merged_live & kBitEdx) != 0;
    facts.other_reg_mask = static_cast<u8>(merged_live & kOtherRegMask);
    facts.other_reg_param = facts.other_reg_mask != 0;

    // An aligned 64-bit stack access may also contain narrower {8, 16, 32}-bit
    // sub-accesses that lie completely inside its 8-byte interval without
    // crossing the internal 4-byte dword boundary (lower.cpp natively lowers
    // sub-slot GP reads/writes on a confirmed u64 argN). Repeated 64-bit
    // accesses at the same start offset are the same parameter (e.g. a load
    // followed by a store). Any other overlapping access (wrong width or
    // crossing the internal dword boundary) re-marks the argument
    // width-unconfirmed.
    for (auto& [offset, arg] : stack_map) {
        (void)offset;
        if (arg.width_bits != 64) continue;
        for (const StackAccess& access : stack_accesses) {
            const u32 begin = access.byte_off;
            const u32 end = begin + access.width_bits / 8u;
            if (end <= arg.stack_off || begin >= arg.stack_off + 8u) continue;
            if (begin == arg.stack_off && access.width_bits == 64) continue;
            const u32 w_bytes = access.width_bits / 8u;
            const bool valid_sub_width =
                access.width_bits == 8 || access.width_bits == 16 ||
                access.width_bits == 32;
            const bool inside_qword =
                begin >= arg.stack_off && end <= arg.stack_off + 8u;
            const bool within_dword_slot =
                ((begin - arg.stack_off) % 4u) + w_bytes <= 4u;
            if (valid_sub_width && inside_qword && within_dword_slot) continue;
            arg.width_unconfirmed = true;
            break;
        }
    }

    facts.width_unconfirmed = false;
    for (const auto& [offset, arg] : stack_map) {
        (void)offset;
        if (arg.width_unconfirmed) {
            facts.width_unconfirmed = true;
            break;
        }
    }

    std::vector<BodyStackArg> raw_stack_args;
    raw_stack_args.reserve(stack_map.size());
    for (auto& [offset, arg] : stack_map) {
        (void)offset;
        if (arg.width_bits == 0) {
            arg.width_bits = 32;
        }
        raw_stack_args.push_back(arg);
    }
    // A narrower access fully inside a wider opaque parameter (e.g. a 64-bit
    // [ebp+8] plus a 16-bit [ebp+0Eh]) is the same parameter, not a second
    // slot. Keep the wide parameter and drop only fully-covered narrow aliases.
    facts.stack_args.reserve(raw_stack_args.size());
    for (const BodyStackArg& arg : raw_stack_args) {
        const u32 arg_bytes = std::max<u32>(4u, (arg.width_bits + 7u) / 8u);
        bool covered = false;
        for (const BodyStackArg& prev : facts.stack_args) {
            const u32 prev_bytes =
                std::max<u32>(4u, (prev.width_bits + 7u) / 8u);
            if (prev.stack_off < arg.stack_off &&
                arg.stack_off + arg_bytes <= prev.stack_off + prev_bytes) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            facts.stack_args.push_back(arg);
        }
    }
    for (const BodyStackArg& arg : facts.stack_args) {
        const u32 bytes = std::max<u32>(4u, (arg.width_bits + 7u) / 8u);
        const u32 end = arg.stack_off + bytes;
        if (end > facts.stack_span_bytes) {
            facts.stack_span_bytes = end;
        }
    }

    // ---- Entry-stack-intact StandardEbp/EhEbp tail thunk fact ----
    // A call-free body with no body stack arguments, no ESP memory access and
    // no indirect jump may tail-jump with ESP == entry ESP. Every reachable
    // exit must be the single external direct jmp and its entry-ESP depth must
    // be statically zero. complete_tail_stack_abi() then merges the target's
    // stack ABI while preserving this caller's own register ABI.
    if (entry_stack_frame && !esp_scan_has_call && esp_depth_usable &&
        !facts.has_esp_memory_access && !facts.has_indirect_jump &&
        facts.stack_args.empty() && !facts.width_unconfirmed &&
        !facts.fp_stack_arg_unconfirmed && !facts.wide_stack_arg &&
        !insns.empty()) {
        std::vector<bool> reachable(insns.size(), false);
        std::vector<std::size_t> work;
        reachable[0] = true;
        work.push_back(0);
        while (!work.empty()) {
            const std::size_t i = work.back();
            work.pop_back();
            for (const std::size_t succ : successors[i]) {
                if (succ < insns.size() && !reachable[succ]) {
                    reachable[succ] = true;
                    work.push_back(succ);
                }
            }
        }
        std::size_t external = 0;
        std::size_t tail_index = static_cast<std::size_t>(-1);
        guest_ea tail_target = 0;
        bool other_exit = false;
        for (std::size_t i = 0; i < insns.size(); ++i) {
            if (!reachable[i]) continue;
            const DecodedInsn& insn = insns[i];
            if (insn.flow == FlowClass::Return ||
                insn.flow == FlowClass::Trap ||
                insn.flow == FlowClass::Unsupported) {
                other_exit = true;
                continue;
            }
            if (insn.flow == FlowClass::Jump) {
                if (insn.branch == BranchKind::Direct &&
                    insn.branch_target.has_value()) {
                    if (index_by_ea.find(*insn.branch_target) ==
                        index_by_ea.end()) {
                        ++external;
                        tail_index = i;
                        tail_target = *insn.branch_target;
                    }
                } else {
                    other_exit = true;
                }
                continue;
            }
            if (insn.flow == FlowClass::Conditional) {
                if (insn.branch == BranchKind::Direct &&
                    insn.branch_target.has_value() &&
                    index_by_ea.find(*insn.branch_target) ==
                        index_by_ea.end()) {
                    other_exit = true;
                }
                continue;
            }
            if (successors[i].empty()) other_exit = true;
        }
        if (!other_exit && external == 1 &&
            tail_index < insns.size() && esp_depth_known[tail_index] &&
            esp_delta_before[tail_index] == 0) {
            // Must-defined GPR mask before the tail jmp: full 32-bit
            // definitions on every reachable path from entry. Unknown /
            // non-converged analysis leaves the mask 0 (the merge then
            // conservatively adds the target's register inputs).
            u8 def_mask = 0;
            {
                const std::size_t n = insns.size();
                std::vector<std::vector<std::size_t>> preds(n);
                for (std::size_t i = 0; i < n; ++i) {
                    for (const std::size_t succ : successors[i]) {
                        if (succ < n) preds[succ].push_back(i);
                    }
                }
                const u8 kTop = kTrackMask;
                std::vector<u8> def_in(n, kTop);
                std::vector<u8> def_out(n, kTop);
                if (reachable[0]) def_in[0] = 0;
                bool changed = true;
                std::size_t iterations = 0;
                while (changed && iterations++ < n * 8u + 64u) {
                    changed = false;
                    for (std::size_t i = 0; i < n; ++i) {
                        if (!reachable[i]) continue;
                        u8 in = 0;
                        if (i != 0) {
                            in = kTop;
                            bool any = false;
                            for (const std::size_t pred : preds[i]) {
                                if (!reachable[pred]) continue;
                                if (!any) {
                                    in = def_out[pred];
                                    any = true;
                                } else {
                                    in &= def_out[pred];
                                }
                            }
                            if (!any) in = kTop;
                        }
                        if (in != def_in[i]) {
                            def_in[i] = in;
                            changed = true;
                        }
                        const u8 out = static_cast<u8>(
                            in | (full32_def_masks[i] & kTrackMask));
                        if (out != def_out[i]) {
                            def_out[i] = out;
                            changed = true;
                        }
                    }
                }
                const bool converged = !changed;
                def_mask = converged
                               ? static_cast<u8>(def_in[tail_index] &
                                                 kTrackMask)
                               : 0;
            }
            facts.entry_stack_tail_ok = true;
            facts.entry_stack_tail_target = tail_target;
            facts.entry_stack_tail_def_mask = def_mask;
        }
    }

    if (facts.ret_count == 0) {
        facts.has_ret = false;
        facts.no_ret = true;
        facts.ret_imm_unique = true;
        facts.ret_imm_conflict = false;
        facts.ret_imm_bytes = 0;
        facts.cleanup_known = true;
        facts.cleanup_callee = false;
    } else if (ret_invalid || ret_imms.size() > 1) {
        facts.has_ret = true;
        facts.no_ret = false;
        facts.ret_imm_unique = false;
        facts.ret_imm_conflict = true;
        facts.ret_imm_bytes = ret_imms.size() == 1 ? *ret_imms.begin() : 0;
        facts.cleanup_known = false;
        facts.cleanup_callee = facts.ret_imm_bytes > 0;
    } else {
        facts.has_ret = true;
        facts.no_ret = false;
        facts.ret_imm_unique = true;
        facts.ret_imm_conflict = false;
        facts.ret_imm_bytes = ret_imms.empty() ? 0 : *ret_imms.begin();
        facts.cleanup_known = true;
        facts.cleanup_callee = facts.ret_imm_bytes > 0;
    }

    // ---- return-kind facts (callee side; every flag fail-closed) ----
    {
        const std::size_t n = insns.size();
        std::vector<bool> reachable(n, false);
        if (n > 0) {
            std::vector<std::size_t> work = {0};
            reachable[0] = true;
            while (!work.empty()) {
                const std::size_t i = work.back();
                work.pop_back();
                for (const std::size_t succ : successors[i]) {
                    if (succ < n && !reachable[succ]) {
                        reachable[succ] = true;
                        work.push_back(succ);
                    }
                }
            }
        }
        std::vector<std::vector<std::size_t>> preds(n);
        for (std::size_t i = 0; i < n; ++i) {
            for (const std::size_t succ : successors[i]) {
                if (succ < n) preds[succ].push_back(i);
            }
        }
        const bool control_ok = !facts.has_indirect_jump &&
                                facts.unsupported_control_flow_count == 0 &&
                                !facts.decode_failed && !facts.liveness_unknown;
        const u8 kDefBits = static_cast<u8>(kBitEax | kBitEdx);

        // (1) Forward must-defined analysis for EAX/EDX on full 32-bit
        // definitions only (CALL clobbers and partial writes do not count).
        std::vector<u8> must_in(n, kDefBits);
        std::vector<u8> must_out(n, kDefBits);
        if (n > 0) must_in[0] = 0;
        bool must_converged = true;
        {
            bool changed = true;
            std::size_t iterations = 0;
            while (changed) {
                changed = false;
                if (++iterations > 100000) {
                    must_converged = false;
                    break;
                }
                for (std::size_t i = 0; i < n; ++i) {
                    if (i != 0 && !preds[i].empty()) {
                        u8 value = kDefBits;
                        for (const std::size_t pred : preds[i]) {
                            value = static_cast<u8>(value & must_out[pred]);
                        }
                        if (value != must_in[i]) {
                            must_in[i] = value;
                            changed = true;
                        }
                    }
                    const u8 out = static_cast<u8>(
                        must_in[i] | full32_def_masks[i]);
                    if (out != must_out[i]) {
                        must_out[i] = out;
                        changed = true;
                    }
                }
            }
        }

        // (2) Strict "64-bit pair" abstract domain: EAX:EDX hold the result
        // of a paired operation on all paths reaching this point. Pair
        // producers (mul/imul/div/idiv/cdq, 32-bit) set it; add/sub/adc/sbb
        // touching only EDX may preserve it; any other write to EAX/EDX (and
        // any CALL) clears it. This is intentionally conservative.
        std::vector<u8> shape_in(n, 1);
        std::vector<u8> shape_out(n, 1);
        if (n > 0) shape_in[0] = 0;
        bool shape_converged = true;
        {
            bool changed = true;
            std::size_t iterations = 0;
            while (changed) {
                changed = false;
                if (++iterations > 100000) {
                    shape_converged = false;
                    break;
                }
                for (std::size_t i = 0; i < n; ++i) {
                    if (i != 0 && !preds[i].empty()) {
                        u8 value = 1;
                        for (const std::size_t pred : preds[i]) {
                            value = static_cast<u8>(value & shape_out[pred]);
                        }
                        if (value != shape_in[i]) {
                            shape_in[i] = value;
                            changed = true;
                        }
                    }
                    const DecodedInsn& insn = insns[i];
                    const u8 def = full32_def_masks[i];
                    const bool writes_eax = (def & kBitEax) != 0;
                    const bool writes_edx = (def & kBitEdx) != 0;
                    u8 out = shape_in[i];
                    if (insn.flow == FlowClass::Call) {
                        out = 0;
                    } else if (writes_eax || writes_edx) {
                        const bool pair_producer =
                            insn.operand_width_bits == 32 &&
                            (insn.op == Op::Mul ||
                             (insn.op == Op::Imul &&
                              insn.operand_count <= 1) ||
                             insn.op == Op::Div || insn.op == Op::Idv ||
                             insn.op == Op::Cdq);
                        const bool preserves =
                            insn.operand_width_bits == 32 && writes_edx &&
                            !writes_eax &&
                            (insn.op == Op::Add || insn.op == Op::Sub ||
                             insn.op == Op::Adc || insn.op == Op::Sbb);
                        if (pair_producer) {
                            out = 1;
                        } else if (preserves) {
                            out = shape_in[i];
                        } else {
                            out = 0;
                        }
                    }
                    if (out != shape_out[i]) {
                        shape_out[i] = out;
                        changed = true;
                    }
                }
            }
        }

        // (3) Forward x87 stack height. Calls are depth-neutral here (delta
        // 0): the scan has no resolved callee return_kind; caller-side call
        // effects are handled at lowering time.
        constexpr int kX87Unknown = -1000000;
        std::vector<int> x87_in(n, kX87Unknown);
        std::vector<int> x87_out(n, kX87Unknown);
        if (n > 0) x87_in[0] = 0;
        bool x87_known = true;
        {
            bool changed = true;
            std::size_t iterations = 0;
            while (changed) {
                changed = false;
                if (++iterations > 100000) {
                    x87_known = false;
                    break;
                }
                for (std::size_t i = 0; i < n; ++i) {
                    if (i != 0 && !preds[i].empty()) {
                        bool any = false;
                        bool same = true;
                        int value = kX87Unknown;
                        for (const std::size_t pred : preds[i]) {
                            if (x87_out[pred] == kX87Unknown) continue;
                            if (!any) {
                                value = x87_out[pred];
                                any = true;
                            } else if (value != x87_out[pred]) {
                                same = false;
                            }
                        }
                        if (any) {
                            if (!same) {
                                x87_known = false;
                                value = kX87Unknown;
                            }
                            if (value != x87_in[i]) {
                                x87_in[i] = value;
                                changed = true;
                            }
                        }
                    }
                    if (x87_in[i] == kX87Unknown) continue;
                    int depth = x87_in[i];
                    const DecodedInsn& insn = insns[i];
                    const X87Desc* desc = find_x87_desc(insn.mnemonic);
                    if (desc != nullptr) {
                        depth += x87_stack_delta(insn.mnemonic, *desc);
                        if (depth < 0 || depth > 8) x87_known = false;
                    } else if (insn.op == Op::Call &&
                               insn.branch_target.has_value() &&
                               callee_x87_effects != nullptr) {
                        const auto eff_it =
                            callee_x87_effects->find(*insn.branch_target);
                        if (eff_it != callee_x87_effects->end()) {
                            depth -= static_cast<int>(eff_it->second.st0_inputs);
                            if (depth < 0) x87_known = false;
                            if (eff_it->second.returns_double) {
                                depth += 1;
                                if (depth > 8) x87_known = false;
                            }
                        }
                    } else if (insn.fp_or_vector && insn.op != Op::Call) {
                        // An x87/FP/vector form outside the shared table is
                        // not modeled: fail closed.
                        x87_known = false;
                    }
                    if (depth != x87_out[i]) {
                        x87_out[i] = depth;
                        changed = true;
                    }
                }
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (find_x87_desc(insns[i].mnemonic) != nullptr) {
                if (x87_in[i] == kX87Unknown || x87_out[i] == kX87Unknown) {
                    x87_known = false;
                }
            } else if (insns[i].fp_or_vector && insns[i].op != Op::Call) {
                x87_known = false;
            }
        }

        std::size_t reachable_rets = 0;
        bool first_ret = true;
        int first_depth = -1;
        bool same_ret_x87_depth = true;
        bool all_eax = true;
        bool all_edx = true;
        bool all_plus1 = true;
        bool all_shape = true;
        for (std::size_t i = 0; i < n; ++i) {
            if (insns[i].op != Op::Ret || !reachable[i]) continue;
            ++reachable_rets;
            const bool eax_def = (must_in[i] & kBitEax) != 0;
            const bool edx_def = (must_in[i] & kBitEdx) != 0;
            const int depth = x87_in[i];
            if (first_ret) {
                first_ret = false;
                first_depth = depth;
            } else if (depth != first_depth) {
                same_ret_x87_depth = false;
            }
            all_eax = all_eax && eax_def;
            all_edx = all_edx && edx_def;
            all_plus1 = all_plus1 && depth == 1;
            all_shape = all_shape && shape_in[i] != 0;
        }
        const bool dataflow_ok = control_ok && must_converged &&
                                 shape_converged;
        ReturnFacts& returns = facts.returns;
        returns = ReturnFacts{};
        returns.has_normal_ret = reachable_rets > 0;
        returns.eax_must_defined_all_rets =
            dataflow_ok && reachable_rets > 0 && all_eax;
        returns.edx_must_defined_all_rets =
            dataflow_ok && reachable_rets > 0 && all_edx;
        returns.u64_shape_evidence =
            dataflow_ok && reachable_rets > 0 && all_shape;
        returns.x87_net_depth_all_rets_plus1 =
            control_ok && x87_known && reachable_rets > 0 && all_plus1;
        returns.ret_sites_consistent =
            dataflow_ok && x87_known && reachable_rets > 0 &&
            reachable_rets == facts.ret_count && !facts.ret_imm_conflict &&
            same_ret_x87_depth;
    }

    out->abi = facts;
    out->direct_calls.clear();
    const auto st0_consumed_after_call = [&](std::size_t call_index) -> bool {
        for (std::size_t j = call_index + 1; j < insns.size(); ++j) {
            if (insns[j].ea !=
                static_cast<guest_ea>(insns[j - 1].ea + insns[j - 1].length)) {
                break;
            }
            if (j != call_index + 1 &&
                block_starts.count(insns[j].ea) != 0) {
                break;  // left the basic block (another path may enter here)
            }
            const DecodedInsn& next = insns[j];
            if (next.flow == FlowClass::Call) {
                return false;  // another call consumes / clobbers the stack
            }
            const X87Desc* desc = find_x87_desc(next.mnemonic);
            if (desc != nullptr) {
                // The first x87 instruction in the same basic block decides:
                // a ST0 consumer is sufficient positive evidence; a push or
                // control instruction fails closed.
                return x87_consumes_st0(*desc);
            }
            if (next.fp_or_vector) {
                return false;  // unknown FP instruction: fail closed
            }
            if (next.flow == FlowClass::Conditional ||
                next.flow == FlowClass::Jump ||
                next.flow == FlowClass::Return ||
                next.flow == FlowClass::Unsupported ||
                next.flow == FlowClass::Trap) {
                break;
            }
        }
        return false;
    };
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const DecodedInsn& insn = insns[i];
        if (insn.flow != FlowClass::Call ||
            insn.branch != BranchKind::Direct ||
            !insn.branch_target.has_value()) {
            continue;
        }
        BodyCallSiteFact call;
        call.caller_ea = input.entry_ea;
        call.site_ea = insn.ea;
        call.target_ea = *insn.branch_target;
        bool upstream = false;
        call.ecx_write_same_block = same_block_write(
            insns, explicit_write_masks, block_starts, frame, i, kBitEcx,
            &upstream);
        call.ecx_write_upstream = upstream;
        call.edx_write_same_block = same_block_write(
            insns, explicit_write_masks, block_starts, frame, i, kBitEdx,
            &upstream);
        call.edx_write_upstream = upstream;
        const std::size_t next = next_contiguous(i);
        if (!facts.liveness_unknown && next != static_cast<std::size_t>(-1)) {
            call.eax_consumed = (live_in[next] & kBitEax) != 0;
            call.edx_consumed = (live_in[next] & kBitEdx) != 0;
            call.st0_consumed = st0_consumed_after_call(i);
        }
        out->direct_calls.push_back(call);
    }
    return true;
}

bool extract_body_abi(const BodyInput& input, BodyAbiFacts* out,
                      std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) *error = "null output";
        return false;
    }
    BodyFunctionScan scan;
    if (!scan_body_function(input, &scan, error)) {
        return false;
    }
    *out = std::move(scan.abi);
    return true;
}

BodyRegCompletion complete_unused_registers(
    const BodyAbiFacts& body, std::span<const BodyCallSiteFact> incoming) {
    BodyRegCompletion completion;
    completion.total_callers = static_cast<u32>(incoming.size());
    for (const BodyCallSiteFact& call : incoming) {
        if (call.ecx_write_same_block || call.ecx_write_upstream) {
            ++completion.ecx_writing_callers;
        }
        if (call.edx_write_same_block || call.edx_write_upstream) {
            ++completion.edx_writing_callers;
        }
    }
    // EDX is never completed from callers: only a body read makes it a
    // parameter (fastcall EDX is rare; caller scratch EDX is not a parameter).
    completion.edx_source =
        body.edx_param ? BodyRegSource::Body : BodyRegSource::None;
    completion.edx_conflict = false;

    if (body.ecx_param) {
        completion.ecx_source = BodyRegSource::Body;
        return completion;
    }
    if (incoming.empty() || completion.ecx_writing_callers == 0) {
        completion.ecx_source = BodyRegSource::None;
        return completion;
    }
    if (completion.ecx_writing_callers != completion.total_callers) {
        completion.ecx_conflict = true;
        completion.ecx_source = BodyRegSource::None;
        return completion;
    }
    bool all_same_block = true;
    for (const BodyCallSiteFact& call : incoming) {
        if (!call.ecx_write_same_block) {
            all_same_block = false;
            break;
        }
    }
    completion.ecx_source = all_same_block ? BodyRegSource::CallerSameBlock
                                          : BodyRegSource::CallerUpstream;
    return completion;
}

bool parse_manual_overrides(std::string_view text, ManualAbiOverride* out,
                            std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) *error = "null override output";
        return false;
    }
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    ManualAbiOverride parsed;
    std::vector<std::pair<guest_ea, std::string>> pending_members;
    std::vector<std::pair<guest_ea, std::string>> pending_denies;
    std::vector<std::pair<std::string, std::vector<std::string>>> pending_regs;
    std::vector<std::pair<std::string, std::string>> pending_unknowns;
    std::vector<std::pair<std::string, ReturnKind>> pending_returns;
    std::vector<std::pair<guest_ea, ReturnKind>> pending_ea_returns;
    std::vector<std::pair<guest_ea, u32>> pending_varargs;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t newline = text.find('\n', begin);
        const bool last = newline == std::string_view::npos;
        const std::size_t end = last ? text.size() : newline;
        ++line_number;
        std::string_view line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::string_view trimmed = trim_view(line);
        if (!trimmed.empty() && trimmed.front() != '#') {
            std::vector<std::string_view> fields;
            std::size_t field_begin = 0;
            while (true) {
                const std::size_t tab = trimmed.find('\t', field_begin);
                if (tab == std::string_view::npos) {
                    fields.push_back(trimmed.substr(field_begin));
                    break;
                }
                fields.push_back(trimmed.substr(field_begin, tab - field_begin));
                field_begin = tab + 1;
            }
            const std::string comment_prefix =
                "override line " + std::to_string(line_number) + ": ";
            if (fields[0] == "GROUP") {
                if (fields.size() < 8) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "GROUP needs at least 8 tab-separated fields";
                    }
                    return false;
                }
                ManualAbiSignature sig;
                sig.group = std::string(trim_view(fields[1]));
                if (sig.group.empty()) {
                    if (error != nullptr) {
                        *error = comment_prefix + "GROUP name is empty";
                    }
                    return false;
                }
                if (parsed.groups.count(sig.group) != 0) {
                    if (error != nullptr) {
                        *error = comment_prefix + "duplicate group " + sig.group;
                    }
                    return false;
                }
                if (!parse_bool_text(fields[2], &sig.ecx) ||
                    !parse_bool_text(fields[3], &sig.edx)) {
                    if (error != nullptr) {
                        *error = comment_prefix + "invalid ecx/edx boolean";
                    }
                    return false;
                }
                std::string stack_error;
                if (!parse_stack_offsets(fields[4], &sig.stack_offsets,
                                         &stack_error)) {
                    if (error != nullptr) {
                        *error = comment_prefix + stack_error;
                    }
                    return false;
                }
                const std::string cleanup(trim_view(fields[5]));
                if (cleanup == "Caller") {
                    sig.cleanup = CleanupOwner::Caller;
                } else if (cleanup == "Callee") {
                    sig.cleanup = CleanupOwner::Callee;
                } else if (cleanup == "Unknown") {
                    sig.cleanup = CleanupOwner::Unknown;
                } else {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "cleanup must be Caller, Callee or Unknown";
                    }
                    return false;
                }
                u32 ret_imm = 0;
                if (!parse_u32_text(fields[6], &ret_imm) || ret_imm > 0xFFFFu) {
                    if (error != nullptr) {
                        *error = comment_prefix + "invalid ret_imm";
                    }
                    return false;
                }
                sig.ret_imm_bytes = static_cast<u16>(ret_imm);
                if (!parse_bool_text(fields[7], &sig.return_unconfirmed)) {
                    if (error != nullptr) {
                        *error = comment_prefix + "invalid return_unconfirmed";
                    }
                    return false;
                }
                for (std::size_t i = 8; i < fields.size(); ++i) {
                    if (i != 8) sig.note += '\t';
                    sig.note += std::string(fields[i]);
                }
                parsed.groups.emplace(sig.group, std::move(sig));
            } else if (fields[0] == "MEMBER") {
                if (fields.size() != 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "MEMBER needs 3 tab-separated fields";
                    }
                    return false;
                }
                const std::string group(trim_view(fields[1]));
                u32 ea_value = 0;
                if (group.empty() || !parse_u32_text(fields[2], &ea_value) ||
                    ea_value == 0) {
                    if (error != nullptr) {
                        *error = comment_prefix + "invalid MEMBER group/EA";
                    }
                    return false;
                }
                pending_members.emplace_back(static_cast<guest_ea>(ea_value),
                                             group);
            } else if (fields[0] == "DENY") {
                if (fields.size() != 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "DENY needs 3 tab-separated fields";
                    }
                    return false;
                }
                const std::string reason(trim_view(fields[1]));
                u32 ea_value = 0;
                if (reason.empty() || !parse_u32_text(fields[2], &ea_value) ||
                    ea_value == 0) {
                    if (error != nullptr) {
                        *error = comment_prefix + "invalid DENY reason/EA";
                    }
                    return false;
                }
                pending_denies.emplace_back(static_cast<guest_ea>(ea_value),
                                            reason);
            } else if (fields[0] == "REGS") {
                if (fields.size() != 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "REGS needs 3 tab-separated fields";
                    }
                    return false;
                }
                const std::string group(trim_view(fields[1]));
                const std::string_view list = trim_view(fields[2]);
                if (group.empty()) {
                    if (error != nullptr) {
                        *error = comment_prefix + "REGS group is empty";
                    }
                    return false;
                }
                std::vector<std::string> regs;
                if (!list.empty() && list != "-" && list != "none") {
                    std::size_t reg_begin = 0;
                    while (reg_begin <= list.size()) {
                        const std::size_t comma = list.find(',', reg_begin);
                        std::string reg(trim_view(
                            comma == std::string_view::npos
                                ? list.substr(reg_begin)
                                : list.substr(reg_begin, comma - reg_begin)));
                        std::transform(
                            reg.begin(), reg.end(), reg.begin(),
                            [](unsigned char c) {
                                return static_cast<char>(std::tolower(c));
                            });
                        if (reg != "eax" && reg != "ebx" && reg != "esi" &&
                            reg != "edi" && reg != "st0") {
                            if (error != nullptr) {
                                *error = comment_prefix +
                                         "REGS only accepts eax/ebx/esi/edi/st0";
                            }
                            return false;
                        }
                        if (reg == "st0") {
                            std::size_t count = 1;
                            for (const std::string& existing : regs) {
                                if (existing == "st0") ++count;
                            }
                            if (count > 8) {
                                if (error != nullptr) {
                                    *error = comment_prefix +
                                             "REGS accepts at most 8 st0 inputs";
                                }
                                return false;
                            }
                        }
                        regs.push_back(std::move(reg));
                        if (comma == std::string_view::npos) break;
                        reg_begin = comma + 1;
                    }
                }
                pending_regs.emplace_back(group, std::move(regs));
            } else if (fields[0] == "UNKNOWN") {
                if (fields.size() != 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "UNKNOWN needs 3 tab-separated fields";
                    }
                    return false;
                }
                const std::string group(trim_view(fields[1]));
                const std::string reasons(trim_view(fields[2]));
                if (group.empty() || reasons.empty()) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "UNKNOWN group/reasons is empty";
                    }
                    return false;
                }
                pending_unknowns.emplace_back(group, reasons);
            } else if (fields[0] == "RET") {
                if (fields.size() < 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "RET needs at least 3 tab-separated fields";
                    }
                    return false;
                }
                const std::string group(trim_view(fields[1]));
                ReturnKind kind = ReturnKind::Unknown;
                if (group.empty() ||
                    !parse_return_kind(fields[2], &kind)) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "invalid RET group or return kind '" +
                                 std::string(trim_view(fields[2])) + "'";
                    }
                    return false;
                }
                pending_returns.emplace_back(group, kind);
            } else if (fields[0] == "RETEA") {
                if (fields.size() < 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "RETEA needs at least 3 tab-separated fields";
                    }
                    return false;
                }
                u32 ea_value = 0;
                ReturnKind kind = ReturnKind::Unknown;
                if (!parse_u32_text(fields[1], &ea_value) || ea_value == 0 ||
                    !parse_return_kind(fields[2], &kind)) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "invalid RETEA EA or return kind '" +
                                 std::string(trim_view(fields[2])) + "'";
                    }
                    return false;
                }
                pending_ea_returns.emplace_back(
                    static_cast<guest_ea>(ea_value), kind);
            } else if (fields[0] == "VARARGS") {
                if (fields.size() < 3) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "VARARGS needs at least 3 tab-separated fields";
                    }
                    return false;
                }
                u32 ea_value = 0;
                u32 min_fixed = 0;
                if (!parse_u32_text(fields[1], &ea_value) || ea_value == 0 ||
                    !parse_u32_text(fields[2], &min_fixed) ||
                    min_fixed == 0) {
                    if (error != nullptr) {
                        *error = comment_prefix +
                                 "invalid VARARGS EA or min_fixed_slots";
                    }
                    return false;
                }
                pending_varargs.emplace_back(static_cast<guest_ea>(ea_value),
                                             min_fixed);
            } else {
                if (error != nullptr) {
                    *error = comment_prefix + "unknown record type '" +
                             std::string(fields[0]) + "'";
                }
                return false;
            }
        }
        if (last) {
            break;
        }
        begin = end + 1;
    }
    for (const auto& [ea, group] : pending_members) {
        if (parsed.groups.count(group) == 0) {
            if (error != nullptr) {
                *error = "member " + hex32(ea) +
                         " references unknown group '" + group + "'";
            }
            return false;
        }
        const auto existing = parsed.members.find(ea);
        if (existing != parsed.members.end() && existing->second != group) {
            if (error != nullptr) {
                *error = "EA " + hex32(ea) +
                         " is a member of more than one override group";
            }
            return false;
        }
        parsed.members[ea] = group;
    }
    for (const auto& [ea, reason] : pending_denies) {
        const auto existing = parsed.denied.find(ea);
        if (existing != parsed.denied.end() && existing->second != reason) {
            if (error != nullptr) {
                *error = "EA " + hex32(ea) +
                         " is denied with more than one reason";
            }
            return false;
        }
        parsed.denied[ea] = reason;
    }
    for (const auto& [group, regs] : pending_regs) {
        const auto found = parsed.groups.find(group);
        if (found == parsed.groups.end()) {
            if (error != nullptr) {
                *error = "REGS references unknown group '" + group + "'";
            }
            return false;
        }
        for (const std::string& reg : regs) {
            if (reg == "eax") found->second.eax = true;
            if (reg == "ebx") found->second.ebx = true;
            if (reg == "esi") found->second.esi = true;
            if (reg == "edi") found->second.edi = true;
            if (reg == "st0") {
                ++found->second.st0_inputs;
                found->second.st0 = true;
            }
        }
    }
    for (const auto& [group, reasons] : pending_unknowns) {
        const auto found = parsed.groups.find(group);
        if (found == parsed.groups.end()) {
            if (error != nullptr) {
                *error = "UNKNOWN references unknown group '" + group + "'";
            }
            return false;
        }
        if (!found->second.unknown_reasons.empty()) {
            found->second.unknown_reasons += ",";
        }
        found->second.unknown_reasons += reasons;
    }
    std::set<std::string> seen_return_groups;
    for (const auto& [group, kind] : pending_returns) {
        const auto found = parsed.groups.find(group);
        if (found == parsed.groups.end()) {
            if (error != nullptr) {
                *error = "RET references unknown group '" + group + "'";
            }
            return false;
        }
        if (!seen_return_groups.insert(group).second) {
            if (error != nullptr) {
                *error = "duplicate RET for group '" + group + "'";
            }
            return false;
        }
        apply_manual_return_kind(&found->second, kind);
    }
    std::set<guest_ea> seen_ea_returns;
    for (const auto& [ea, kind] : pending_ea_returns) {
        if (!seen_ea_returns.insert(ea).second) {
            if (error != nullptr) {
                *error = "duplicate RETEA for " + hex32(ea);
            }
            return false;
        }
        const auto member = parsed.members.find(ea);
        if (member == parsed.members.end()) {
            if (error != nullptr) {
                *error = "RETEA references non-member EA " + hex32(ea);
            }
            return false;
        }
        const auto group = parsed.groups.find(member->second);
        if (group == parsed.groups.end()) {
            if (error != nullptr) {
                *error = "RETEA EA " + hex32(ea) +
                         " references missing group '" + member->second + "'";
            }
            return false;
        }
        ManualAbiSignature effective = group->second;
        apply_manual_return_kind(&effective, kind);
        parsed.ea_signatures.emplace(ea, std::move(effective));
    }
    for (const auto& [ea, min_fixed] : pending_varargs) {
        if (!parsed.varargs_min_fixed_slots.emplace(ea, min_fixed).second) {
            if (error != nullptr) {
                *error = "duplicate VARARGS for " + hex32(ea);
            }
            return false;
        }
    }
    *out = std::move(parsed);
    return true;
}

bool load_manual_overrides_file(const std::string& path,
                                ManualAbiOverride* out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error != nullptr) *error = "cannot open override file: " + path;
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) {
        if (error != nullptr) *error = "failed while reading override file: " + path;
        return false;
    }
    return parse_manual_overrides(text, out, error);
}

const ManualAbiSignature* find_manual_signature(
    const ManualAbiOverride& overrides, guest_ea ea, std::string* group) {
    const auto member = overrides.members.find(ea);
    if (member == overrides.members.end()) {
        return nullptr;
    }
    if (group != nullptr) {
        *group = member->second;
    }
    const auto ea_signature = overrides.ea_signatures.find(ea);
    if (ea_signature != overrides.ea_signatures.end()) {
        return &ea_signature->second;
    }
    const auto signature = overrides.groups.find(member->second);
    if (signature == overrides.groups.end()) {
        return nullptr;
    }
    return &signature->second;
}

namespace {

u32 stack_arg_dword_slots(const BodyStackArg& param) {
    const u32 width = param.width_bits == 0 ? 32u : param.width_bits;
    return width <= 32u ? 1u : (width + 31u) / 32u;
}

// A confirmed auto-inferred Callee `ret imm` owns `ret_imm_bytes / 4` stack
// slots even when the body never touches some of them. Complete the sparse
// observed slot list only when every observed slot is a confirmed aligned
// 8/16/32-bit slot (or an aligned 64-bit slot occupying two complete dword
// slots) inside the cleanup span; manual overrides and unconfirmed
// widths/types keep their sparse list untouched.
void complete_callee_stack_slots(BodyAbiResolution& resolution) {
    if (!resolution.generated || resolution.manual) return;
    if (resolution.cleanup != CleanupOwner::Callee) return;
    if (resolution.ret_imm_bytes == 0 ||
        resolution.ret_imm_bytes % 4 != 0) {
        return;
    }
    if (resolution.width_unconfirmed || resolution.type_unconfirmed) return;
    for (const u32 off : resolution.stack_offsets) {
        if (off % 4 != 0 || off >= resolution.ret_imm_bytes) return;
    }
    std::vector<u32> covered;
    for (const BodyStackArg& param : resolution.stack_params) {
        const u32 width = param.width_bits == 0 ? 32u : param.width_bits;
        const bool known_slot_width =
            width == 8 || width == 16 || width == 32 || width == 64;
        if (param.width_unconfirmed || !known_slot_width ||
            param.stack_off % 4 != 0 ||
            param.stack_off >= resolution.ret_imm_bytes) {
            return;
        }
        for (u32 q = 0; q < stack_arg_dword_slots(param); ++q) {
            const u32 off = param.stack_off + q * 4u;
            if (off >= resolution.ret_imm_bytes) return;
            covered.push_back(off);
        }
    }
    const auto has_off = [](const std::vector<u32>& list, u32 off) {
        return std::find(list.begin(), list.end(), off) != list.end();
    };
    for (u32 off = 0; off < resolution.ret_imm_bytes; off += 4) {
        if (!has_off(resolution.stack_offsets, off)) {
            resolution.stack_offsets.push_back(off);
        }
        if (has_off(covered, off)) continue;
        BodyStackArg param;
        param.stack_off = off;
        param.ebp_disp = 8u + off;
        param.width_bits = 32;
        resolution.stack_params.push_back(param);
    }
    std::sort(resolution.stack_offsets.begin(),
              resolution.stack_offsets.end());
    resolution.stack_offsets.erase(
        std::unique(resolution.stack_offsets.begin(),
                    resolution.stack_offsets.end()),
        resolution.stack_offsets.end());
    std::sort(resolution.stack_params.begin(), resolution.stack_params.end(),
              [](const BodyStackArg& a, const BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    resolution.stack_params.erase(
        std::unique(resolution.stack_params.begin(),
                    resolution.stack_params.end(),
                    [](const BodyStackArg& a, const BodyStackArg& b) {
                        return a.stack_off == b.stack_off;
                    }),
        resolution.stack_params.end());
}

// A confirmed auto-inferred Caller-cleanup body still owns a contiguous run of
// caller-pushed dword arguments: the body only mentions the slots it reads or
// writes, so a sparse observed set such as {4} or {0,4,12} means the call site
// pushes every slot from 0 through the highest observed end offset. Fill the
// missing slots with unaccessed 32-bit placeholders only for a confirmed
// aligned/narrow auto Caller shape; manual overrides, unconfirmed widths/types,
// unaligned offsets and wider arguments keep their sparse list untouched.
void complete_caller_sparse_stack_slots(BodyAbiResolution& resolution) {
    if (!resolution.generated || resolution.manual) return;
    if (resolution.cleanup != CleanupOwner::Caller) return;
    if (resolution.stack_offsets.empty()) return;
    if (resolution.width_unconfirmed || resolution.type_unconfirmed) return;
    for (const u32 off : resolution.stack_offsets) {
        if (off % 4 != 0) return;
    }
    u32 max_end = 0;
    for (const u32 off : resolution.stack_offsets) {
        max_end = std::max(max_end, off + 4u);
    }
    std::vector<u32> covered;
    for (const BodyStackArg& param : resolution.stack_params) {
        const u32 width = param.width_bits == 0 ? 32u : param.width_bits;
        const bool known_slot_width =
            width == 8 || width == 16 || width == 32 || width == 64;
        if (param.width_unconfirmed || !known_slot_width ||
            param.stack_off % 4 != 0) {
            return;
        }
        for (u32 q = 0; q < stack_arg_dword_slots(param); ++q) {
            covered.push_back(param.stack_off + q * 4u);
        }
        max_end = std::max(max_end, param.stack_off +
                                        stack_arg_dword_slots(param) * 4u);
    }
    const auto has_off = [](const std::vector<u32>& list, u32 off) {
        return std::find(list.begin(), list.end(), off) != list.end();
    };
    for (u32 off = 0; off < max_end; off += 4) {
        if (!has_off(resolution.stack_offsets, off)) {
            resolution.stack_offsets.push_back(off);
        }
        if (has_off(covered, off)) continue;
        BodyStackArg param;
        param.stack_off = off;
        param.ebp_disp = 8u + off;
        param.width_bits = 32;
        resolution.stack_params.push_back(param);
    }
    std::sort(resolution.stack_offsets.begin(),
              resolution.stack_offsets.end());
    resolution.stack_offsets.erase(
        std::unique(resolution.stack_offsets.begin(),
                    resolution.stack_offsets.end()),
        resolution.stack_offsets.end());
    std::sort(resolution.stack_params.begin(), resolution.stack_params.end(),
              [](const BodyStackArg& a, const BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    resolution.stack_params.erase(
        std::unique(resolution.stack_params.begin(),
                    resolution.stack_params.end(),
                    [](const BodyStackArg& a, const BodyStackArg& b) {
                        return a.stack_off == b.stack_off;
                    }),
        resolution.stack_params.end());
}

}  // namespace

bool body_type_unconfirmed(const BodyAbiFacts& body) {
    if (body.fp_stack_arg_unconfirmed) return true;
    if (!body.wide_stack_arg) return false;
    // A confirmed aligned 64-bit stack argument is rendered as uint64_t and
    // occupies two complete dword slots. Everything wider (80/128-bit) or any
    // width-unconfirmed 64-bit observation stays type-unconfirmed.
    for (const BodyStackArg& arg : body.stack_args) {
        if (arg.width_bits > 32 &&
            !(arg.width_bits == 64 && !arg.width_unconfirmed)) {
            return true;
        }
    }
    return false;
}

BodyAbiResolution resolve_body_abi(const BodyAbiFacts& body,
                                   const BodyRegCompletion& completion,
                                   const ManualAbiSignature* manual,
                                   bool extent_ok, bool extent_complete) {
    BodyAbiResolution resolution;
    if (manual != nullptr) {
        resolution.generated = true;
        resolution.manual = true;
        resolution.manual_group = manual->group;
        resolution.ecx = manual->ecx;
        resolution.ecx_source = BodyRegSource::Manual;
        resolution.edx = manual->edx;
        resolution.edx_source = BodyRegSource::Manual;
        resolution.eax = manual->eax;
        resolution.ebx = manual->ebx;
        resolution.esi = manual->esi;
        resolution.edi = manual->edi;
        resolution.st0_inputs =
            manual->st0_inputs != 0
                ? manual->st0_inputs
                : (manual->st0 ? static_cast<u8>(1u) : static_cast<u8>(0u));
        resolution.st0 = resolution.st0_inputs != 0;
        resolution.stack_offsets = manual->stack_offsets;
        std::sort(resolution.stack_offsets.begin(),
                  resolution.stack_offsets.end());
        resolution.stack_offsets.erase(
            std::unique(resolution.stack_offsets.begin(),
                        resolution.stack_offsets.end()),
            resolution.stack_offsets.end());
        for (const u32 offset : resolution.stack_offsets) {
            BodyStackArg param;
            param.stack_off = offset;
            param.ebp_disp = 8u + offset;
            param.width_bits = 32;
            bool found = false;
            for (const BodyStackArg& body_arg : body.stack_args) {
                if (body_arg.stack_off == offset) {
                    // A manual override that lists a slot inside a wider
                    // body-observed argument decomposes that argument into
                    // 32-bit slots (e.g. 0,4 for a double stack argument).
                    const u8 body_width =
                        body_arg.width_bits == 0 ? 32u : body_arg.width_bits;
                    const u32 body_bytes = (body_width + 7u) / 8u;
                    bool decomposed = false;
                    if (body_width > 32) {
                        for (const u32 other : manual->stack_offsets) {
                            if (other > body_arg.stack_off &&
                                other < body_arg.stack_off + body_bytes) {
                                decomposed = true;
                                break;
                            }
                        }
                    }
                    param = body_arg;
                    if (decomposed) {
                        param.width_bits = 32;
                        param.width_unconfirmed = false;
                    }
                    found = true;
                    break;
                }
            }
            (void)found;
            resolution.stack_params.push_back(param);
        }
        resolution.cleanup = manual->cleanup;
        resolution.ret_imm_bytes = manual->ret_imm_bytes;
        resolution.ret_imm_unique = true;
        resolution.no_ret = body.no_ret;
        resolution.return_unconfirmed = manual->return_unconfirmed;
        resolution.return_kind = manual->return_kind;
        resolution.return_source = manual->return_source;
        bool manual_wide = false;
        for (const BodyStackArg& param : resolution.stack_params) {
            if (param.width_bits > 32) manual_wide = true;
        }
        // A manual signature listing only 32-bit stack slots confirms the
        // slot widths even when the body performed a wide/FP stack access.
        resolution.width_unconfirmed = manual_wide && body.width_unconfirmed;
        resolution.type_unconfirmed =
            manual_wide && body_type_unconfirmed(body);
        resolution.unknown_reasons = manual->unknown_reasons;
        // A manual group whose only uncertainty was an old UNKNOWN marker can
        // be rechecked against the current body facts. Only a fully confirmed
        // auto resolution may replace the stale manual shape (ECX/EDX,
        // EBX/ESI/EDI, stack params, cleanup). Explicit manual-only semantics
        // (return kind/source, EAX, hidden ST0 inputs, varargs) are preserved.
        if (!manual->unknown_reasons.empty() && extent_ok && extent_complete) {
            const BodyAbiResolution auto_res =
                resolve_body_abi(body, completion, nullptr, extent_ok,
                                 extent_complete);
            if (auto_res.generated && !auto_res.manual &&
                auto_res.unsupported_reason.empty() &&
                auto_res.unknown_reasons.empty() &&
                !auto_res.width_unconfirmed && !auto_res.type_unconfirmed &&
                !body.decode_failed && !body.liveness_unknown &&
                body.unsupported_control_flow_count == 0) {
                resolution.ecx = auto_res.ecx;
                resolution.ecx_source = auto_res.ecx_source;
                resolution.edx = auto_res.edx;
                resolution.edx_source = auto_res.edx_source;
                resolution.ebx = auto_res.ebx;
                resolution.esi = auto_res.esi;
                resolution.edi = auto_res.edi;
                resolution.stack_offsets = auto_res.stack_offsets;
                resolution.stack_params = auto_res.stack_params;
                resolution.cleanup = auto_res.cleanup;
                resolution.ret_imm_bytes = auto_res.ret_imm_bytes;
                resolution.ret_imm_unique = auto_res.ret_imm_unique;
                resolution.no_ret = auto_res.no_ret;
                resolution.width_unconfirmed = false;
                resolution.type_unconfirmed = false;
                resolution.unknown_reasons.clear();
            }
        }
        if (resolution.unknown_reasons == "regs_unconfirmed" && extent_ok &&
            extent_complete && !body.decode_failed && !body.liveness_unknown &&
            body.unsupported_control_flow_count == 0 &&
            body.indirect_call_count == 0) {
            resolution.eax = resolution.eax || body.eax_param;
            if (!resolution.ecx &&
                (body.ecx_param ||
                 completion.ecx_source != BodyRegSource::None)) {
                resolution.ecx = true;
                resolution.ecx_source =
                    body.ecx_param ? BodyRegSource::Body
                                   : completion.ecx_source;
            }
            if (!resolution.edx &&
                (body.edx_param ||
                 completion.edx_source != BodyRegSource::None)) {
                resolution.edx = true;
                resolution.edx_source =
                    body.edx_param ? BodyRegSource::Body
                                   : completion.edx_source;
            }
            resolution.ebx =
                resolution.ebx || (body.other_reg_mask & kBitEbx) != 0;
            resolution.esi =
                resolution.esi || (body.other_reg_mask & kBitEsi) != 0;
            resolution.edi =
                resolution.edi || (body.other_reg_mask & kBitEdi) != 0;
            resolution.unknown_reasons.clear();
        }
        return resolution;
    }
    if (!extent_ok) {
        resolution.unsupported_reason = "extent_fail";
        return resolution;
    }
    if (body.decode_failed) {
        resolution.unsupported_reason = "decode_failed";
        return resolution;
    }
    if (body.liveness_unknown) {
        resolution.unsupported_reason = "liveness_unknown";
        return resolution;
    }
    if (body.unsupported_control_flow_count > 0) {
        resolution.unsupported_reason = "unsupported_control_flow";
        return resolution;
    }
    if (body.frame == BodyFrameKind::EhPartial) {
        resolution.unsupported_reason = "eh_partial";
        return resolution;
    }
    if (body.frame == BodyFrameKind::Unknown) {
        resolution.unsupported_reason = "unknown_frame";
        return resolution;
    }
    if (body.frame == BodyFrameKind::Frameless) {
        // Direct tail / ESP-tail inheritance is decided by the generator
        // (choose_tail_target + inherit_tail_abi) before this resolver runs.
        // A frameless ESP access that the entry-ESP depth scan proved to be a
        // declared entry stack argument is a normal stack_params fact; only
        // unresolved ESP windows keep the old fail-closed refusal.
        if (body.esp_memory_unresolved) {
            resolution.unsupported_reason = "frameless_esp";
            return resolution;
        }
        // Frameless no-ESP indirect jumps that are not an explicit manual tail
        // thunk (e.g. jump-table dispatch in old gen_instruction functions)
        // still use body facts; the 11 direct/indirect tail exceptions are
        // supplied as manual signatures.
        if (!extent_complete) {
            const bool has_evidence =
                body.ecx_param || body.edx_param ||
                !body.stack_args.empty();
            if (!has_evidence) {
                resolution.unsupported_reason = "frameless_extent_no_evidence";
                return resolution;
            }
        }
    }
    if (body.indexed_stack_arg) {
        resolution.unsupported_reason = "indexed_stack_arg";
        return resolution;
    }
    if (body.ret_imm_conflict) {
        resolution.unsupported_reason = "ret_imm_conflict";
        return resolution;
    }
    resolution.generated = true;
    resolution.manual = false;
    if (completion.ecx_conflict) {
        resolution.unknown_reasons = "caller_conflict_ecx";
    }
    if (!extent_complete) {
        if (!resolution.unknown_reasons.empty()) {
            resolution.unknown_reasons += ",";
        }
        resolution.unknown_reasons += "extent_incomplete";
    }
    resolution.ecx_source =
        body.ecx_param ? BodyRegSource::Body : completion.ecx_source;
    resolution.ecx = body.ecx_param ||
                     completion.ecx_source != BodyRegSource::None;
    resolution.edx_source =
        body.edx_param ? BodyRegSource::Body : completion.edx_source;
    resolution.edx = body.edx_param ||
                     completion.edx_source != BodyRegSource::None;
    resolution.ebx = (body.other_reg_mask & kBitEbx) != 0;
    resolution.esi = (body.other_reg_mask & kBitEsi) != 0;
    resolution.edi = (body.other_reg_mask & kBitEdi) != 0;
    for (const BodyStackArg& arg : body.stack_args) {
        resolution.stack_offsets.push_back(arg.stack_off);
        resolution.stack_params.push_back(arg);
    }
    resolution.cleanup =
        body.cleanup_callee ? CleanupOwner::Callee : CleanupOwner::Caller;
    resolution.ret_imm_bytes = body.ret_imm_bytes;
    resolution.ret_imm_unique = body.ret_imm_unique;
    resolution.no_ret = body.no_ret;
    resolution.return_unconfirmed = true;
    resolution.width_unconfirmed = body.width_unconfirmed;
    resolution.type_unconfirmed = body_type_unconfirmed(body);
    complete_callee_stack_slots(resolution);
    complete_caller_sparse_stack_slots(resolution);
    return resolution;
}

bool validate_varargs_min_fixed(const BodyAbiResolution& resolution,
                                u32 min_fixed_slots, std::string* error) {
    const auto fail = [&](const char* text) {
        if (error != nullptr) *error = text;
        return false;
    };
    if (!resolution.generated) return fail("ABI is not generated");
    if (min_fixed_slots == 0) return fail("min_fixed_slots is zero");
    if (resolution.cleanup != CleanupOwner::Caller) {
        return fail("cleanup is not Caller");
    }
    if (resolution.ret_imm_bytes != 0) return fail("ret_imm is not zero");
    if (!resolution.ret_imm_unique) return fail("ret_imm is not unique");
    if (resolution.no_ret) return fail("no_ret");
    if (resolution.st0 || resolution.st0_inputs != 0) {
        return fail("hidden st0 input");
    }
    if (resolution.width_unconfirmed || resolution.type_unconfirmed) {
        return fail("width/type unconfirmed");
    }
    std::vector<BodyStackArg> params = resolution.stack_params;
    if (params.empty()) {
        return fail("stack_params is empty");
    }
    std::sort(params.begin(), params.end(),
              [](const BodyStackArg& a, const BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    for (std::size_t k = 0; k < params.size(); ++k) {
        if (params[k].stack_off != static_cast<u32>(k) * 4u) {
            return fail("stack slots are not contiguous from 0");
        }
    }
    if (min_fixed_slots >= params.size()) {
        return fail("min_fixed_slots is not below the declared slot count");
    }
    for (std::size_t k = min_fixed_slots; k < params.size(); ++k) {
        const BodyStackArg& arg = params[k];
        if (!arg.address_taken || arg.read || arg.write) {
            return fail("trailing variadic slot is not address-taken-only");
        }
        if (arg.width_bits > 32) {
            return fail("trailing variadic slot is wider than 32 bits");
        }
    }
    return true;
}

BodyTailTarget choose_tail_target(const BodyAbiFacts& body,
                                  std::span<const guest_ea> function_entries,
                                  guest_ea self_ea) {
    const auto contains = [&](guest_ea ea) {
        return std::binary_search(function_entries.begin(),
                                  function_entries.end(), ea);
    };
    if (body.frame == BodyFrameKind::Frameless && body.esp_tail_pattern &&
        body.esp_tail_target != 0 && body.esp_tail_target != self_ea &&
        contains(body.esp_tail_target)) {
        BodyTailTarget target;
        target.inherit = true;
        target.target_ea = body.esp_tail_target;
        return target;
    }
    if (body.frame == BodyFrameKind::Frameless &&
        !body.has_esp_memory_access && !body.has_indirect_jump) {
        guest_ea found = 0;
        std::size_t count = 0;
        for (const guest_ea target : body.direct_jump_targets) {
            if (target == self_ea || !contains(target)) continue;
            found = target;
            ++count;
        }
        if (count == 1) {
            BodyTailTarget target;
            target.inherit = true;
            target.target_ea = found;
            return target;
        }
    }
    if ((body.frame == BodyFrameKind::StandardEbp ||
         body.frame == BodyFrameKind::EhEbp) &&
        body.entry_stack_tail_ok && body.stack_args.empty() &&
        !body.has_esp_memory_access && !body.has_indirect_jump &&
        body.entry_stack_tail_target != 0 &&
        body.entry_stack_tail_target != self_ea &&
        contains(body.entry_stack_tail_target)) {
        BodyTailTarget target;
        target.inherit = true;
        target.entry_stack = true;
        target.target_ea = body.entry_stack_tail_target;
        return target;
    }
    return {};
}

BodyAbiResolution inherit_tail_abi(const BodyAbiResolution& target,
                                   guest_ea target_ea) {
    BodyAbiResolution result = target;
    result.generated = true;
    result.manual = false;
    result.manual_group.clear();
    result.inherited = true;
    result.inherited_from = target_ea;
    result.ecx_source =
        result.ecx ? BodyRegSource::Inherited : BodyRegSource::None;
    result.edx_source =
        result.edx ? BodyRegSource::Inherited : BodyRegSource::None;
    // Keep the target's return_kind/return_source and return_unconfirmed:
    // a tail caller that inherits a confirmed return must not become
    // unconfirmed again merely because its body is a jump thunk.
    return result;
}

BodyAbiResolution complete_tail_stack_abi(const BodyAbiResolution& caller_own,
                                          const BodyAbiResolution& target,
                                          guest_ea target_ea,
                                          const BodyAbiFacts* caller_body) {
    const auto fail_closed = [](const char* reason) {
        BodyAbiResolution failed;
        failed.generated = false;
        failed.unsupported_reason = reason;
        return failed;
    };
    if (target_ea == 0) return fail_closed("tail_abi_conflict");
    if (!caller_own.generated || caller_own.manual) {
        return fail_closed("tail_abi_caller_unsupported");
    }
    if (!target.generated) return fail_closed("tail_abi_target_unsupported");
    if (target.width_unconfirmed || target.type_unconfirmed) {
        return fail_closed("tail_abi_target_unconfirmed");
    }
    if (target.varargs_min_fixed_slots != 0) {
        return fail_closed("tail_abi_target_varargs");
    }
    // Mirror call_gate_reliable(): only the two caller-evidence conflict
    // markers are allowlisted; any other target unknown keeps this closed.
    {
        const std::string& reasons = target.unknown_reasons;
        std::size_t begin = 0;
        while (begin < reasons.size()) {
            const std::size_t comma = reasons.find(',', begin);
            const std::size_t end =
                comma == std::string::npos ? reasons.size() : comma;
            std::string token = reasons.substr(begin, end - begin);
            std::size_t first = 0;
            while (first < token.size() &&
                   std::isspace(static_cast<unsigned char>(token[first]))) {
                ++first;
            }
            std::size_t last = token.size();
            while (last > first &&
                   std::isspace(static_cast<unsigned char>(token[last - 1]))) {
                --last;
            }
            token = token.substr(first, last - first);
            if (!token.empty() && token != "caller_conflict_ecx" &&
                token != "caller_conflict_edx") {
                return fail_closed("tail_abi_target_unknown");
            }
            if (comma == std::string::npos) break;
            begin = comma + 1;
        }
    }
    if (target.cleanup == CleanupOwner::Unknown || !target.ret_imm_unique ||
        target.ret_imm_bytes % 4u != 0) {
        return fail_closed("tail_abi_target_cleanup");
    }
    // Target stack slots: contiguous dword slots from offset 0.
    std::vector<u32> target_offsets;
    if (!target.stack_params.empty()) {
        for (const BodyStackArg& arg : target.stack_params) {
            target_offsets.push_back(arg.stack_off);
        }
    } else {
        target_offsets = target.stack_offsets;
    }
    std::sort(target_offsets.begin(), target_offsets.end());
    target_offsets.erase(
        std::unique(target_offsets.begin(), target_offsets.end()),
        target_offsets.end());
    for (std::size_t k = 0; k < target_offsets.size(); ++k) {
        if (target_offsets[k] != static_cast<u32>(k) * 4u) {
            return fail_closed("tail_abi_target_sparse");
        }
    }
    for (const BodyStackArg& arg : target.stack_params) {
        const u32 width = arg.width_bits == 0 ? 32u : arg.width_bits;
        if (width != 32u || arg.width_unconfirmed) {
            return fail_closed("tail_abi_target_slot_width");
        }
    }
    BodyAbiResolution result = caller_own;
    result.generated = true;
    result.manual = false;
    result.manual_group.clear();
    result.unsupported_reason.clear();
    result.unsupported_detail.clear();
    // Register inputs: the caller keeps every register input it already had
    // (union, never overwrite). A register input required by the target is
    // added to the caller's signature only when the caller body does not
    // define that register on every path to the jmp. An unknown/absent body
    // mask is conservative: the target register is added rather than silently
    // forwarding the generated local's zero initial value.
    const u8 defined_mask =
        (caller_body != nullptr && caller_body->entry_stack_tail_ok)
            ? caller_body->entry_stack_tail_def_mask
            : 0;
    const auto add_register_input = [&](bool target_flag, bool caller_flag,
                                        u8 gpr_index) {
        return target_flag && !caller_flag &&
               (defined_mask & static_cast<u8>(1u << gpr_index)) == 0;
    };
    if (add_register_input(target.eax, caller_own.eax, 0)) {
        result.eax = true;
    }
    if (add_register_input(target.ecx, caller_own.ecx, 1)) {
        result.ecx = true;
        result.ecx_source = BodyRegSource::Inherited;
    }
    if (add_register_input(target.edx, caller_own.edx, 2)) {
        result.edx = true;
        result.edx_source = BodyRegSource::Inherited;
    }
    if (add_register_input(target.ebx, caller_own.ebx, 3)) {
        result.ebx = true;
    }
    if (add_register_input(target.esi, caller_own.esi, 6)) {
        result.esi = true;
    }
    if (add_register_input(target.edi, caller_own.edi, 7)) {
        result.edi = true;
    }
    // Stack parameters: an empty caller stack list adopts the target's slots
    // (including their observed width/read/write facts); a caller that already
    // declares stack parameters must match the target slot set exactly and
    // keeps its own body observations.
    std::vector<u32> caller_offsets;
    if (!caller_own.stack_params.empty()) {
        for (const BodyStackArg& arg : caller_own.stack_params) {
            caller_offsets.push_back(arg.stack_off);
        }
    } else {
        caller_offsets = caller_own.stack_offsets;
    }
    std::sort(caller_offsets.begin(), caller_offsets.end());
    caller_offsets.erase(
        std::unique(caller_offsets.begin(), caller_offsets.end()),
        caller_offsets.end());
    if (caller_offsets.empty()) {
        result.stack_offsets = target_offsets;
        result.stack_params = target.stack_params;
        if (result.stack_params.empty()) {
            for (const u32 offset : target_offsets) {
                BodyStackArg param;
                param.stack_off = offset;
                param.ebp_disp = 8u + offset;
                param.width_bits = 32;
                result.stack_params.push_back(param);
            }
        }
        // The target's stack-parameter observations belong to the target
        // body (a `lea [ebp+8]` there is not the tail caller taking the
        // address of its own incoming argument). The caller adopts the slot
        // description, but keeps its own caller-own address_taken facts: its
        // own stack_params were empty here, so no inherited slot is
        // address-taken from the caller's side.
        for (BodyStackArg& arg : result.stack_params) {
            arg.address_taken = false;
        }
    } else if (caller_offsets != target_offsets) {
        return fail_closed("tail_abi_stack_conflict");
    }
    // Cleanup: a no-ret tail-only caller adopts the target's cleanup/ret_imm;
    // a caller with its own rets must already agree with the target.
    if (caller_own.no_ret) {
        result.cleanup = target.cleanup;
        result.ret_imm_bytes = target.ret_imm_bytes;
        result.ret_imm_unique = target.ret_imm_unique;
        result.no_ret = target.no_ret;
    } else if (caller_own.cleanup != target.cleanup ||
               caller_own.ret_imm_bytes != target.ret_imm_bytes ||
               caller_own.ret_imm_unique != target.ret_imm_unique) {
        return fail_closed("tail_abi_cleanup_conflict");
    }
    // Return kind: an unknown caller adopts the target's kind/source; two
    // known kinds must agree or this stays unresolved.
    if (caller_own.return_kind == ReturnKind::Unknown) {
        result.return_kind = target.return_kind;
        result.return_source = target.return_source;
        result.return_unconfirmed = target.return_unconfirmed;
    } else if (target.return_kind != ReturnKind::Unknown &&
               target.return_kind != caller_own.return_kind) {
        return fail_closed("tail_abi_return_kind_conflict");
    }
    result.inherited = true;
    result.inherited_from = target_ea;
    return result;
}

std::pair<ReturnKind, ReturnSource> infer_return_kind(
    const ReturnFacts& facts, const CallerReturnUse& caller,
    ReturnKind manual_kind) {
    if (manual_kind != ReturnKind::Unknown) {
        return {manual_kind, ReturnSource::Manual};
    }
    if (!facts.has_normal_ret || !facts.ret_sites_consistent) {
        return {ReturnKind::Unknown, ReturnSource::Unconfirmed};
    }
    if (facts.x87_net_depth_all_rets_plus1 && caller.st0_consumed) {
        return {ReturnKind::Double, ReturnSource::Inferred};
    }
    if (facts.eax_must_defined_all_rets && facts.edx_must_defined_all_rets &&
        (facts.u64_shape_evidence || caller.edx_consumed)) {
        return {ReturnKind::U64, ReturnSource::Inferred};
    }
    if (facts.eax_must_defined_all_rets) {
        return {ReturnKind::U32, ReturnSource::Inferred};
    }
    return {ReturnKind::Unknown, ReturnSource::Unconfirmed};
}

std::string render_body_skeleton_definition(
    guest_ea ea, const std::string& symbol,
    const BodyAbiResolution& resolution, const BodyAbiFacts& body) {
    std::vector<BodyStackArg> stack_params = resolution.stack_params;
    if (stack_params.empty()) {
        for (const u32 offset : resolution.stack_offsets) {
            BodyStackArg param;
            param.stack_off = offset;
            param.ebp_disp = 8u + offset;
            param.width_bits = 32;
            for (const BodyStackArg& arg : body.stack_args) {
                if (arg.stack_off == offset) {
                    param = arg;
                    break;
                }
            }
            stack_params.push_back(param);
        }
    }
    std::sort(stack_params.begin(), stack_params.end(),
              [](const BodyStackArg& a, const BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    stack_params.erase(
        std::unique(stack_params.begin(), stack_params.end(),
                    [](const BodyStackArg& a, const BodyStackArg& b) {
                        return a.stack_off == b.stack_off;
                    }),
        stack_params.end());

    std::vector<std::string> names;
    std::vector<std::string> mappings;
    const auto add_register = [&](bool present, const char* arg_name,
                                  const char* reg_name,
                                  const std::string& source) {
        if (!present) return;
        names.push_back(arg_name);
        mappings.push_back(std::string(arg_name) + "=" + reg_name +
                           (source.empty() ? std::string()
                                           : "(source=" + source + ")"));
    };
    add_register(resolution.ecx, "ecx_arg", "ECX",
                 resolution.manual
                     ? std::string("manual")
                     : std::string(body_reg_source_name(resolution.ecx_source)));
    add_register(resolution.edx, "edx_arg", "EDX",
                 resolution.manual
                     ? std::string("manual")
                     : std::string(body_reg_source_name(resolution.edx_source)));
    add_register(resolution.eax, "eax_arg", "EAX", std::string("manual"));
    const std::string other_source =
        resolution.manual ? std::string("manual") : std::string("body");
    add_register(resolution.ebx, "ebx_arg", "EBX", other_source);
    add_register(resolution.esi, "esi_arg", "ESI", other_source);
    add_register(resolution.edi, "edi_arg", "EDI", other_source);
    const u8 st0_count =
        resolution.st0_inputs != 0
            ? resolution.st0_inputs
            : (resolution.st0 ? static_cast<u8>(1u) : static_cast<u8>(0u));
    for (u8 i = 0; i < st0_count; ++i) {
        const std::string name =
            "st" + std::to_string(st0_count - 1u - i) + "_arg";
        names.push_back(name);
        mappings.push_back(name + "=ST0(source=manual)");
    }

    for (const BodyStackArg& arg : stack_params) {
        const u32 offset = arg.stack_off;
        const u32 slot = offset / 4u;
        const std::string name = "arg" + std::to_string(slot);
        names.push_back(name);
        std::string mapping = name + "=[ebp+" +
                              std::to_string(8u + offset) + "]";
        mapping += " width=" + std::to_string(arg.width_bits);
        if (arg.read) mapping += " read";
        if (arg.write) mapping += " write";
        if (arg.address_taken) mapping += " address_taken";
        if (arg.width_unconfirmed) mapping += " width_unconfirmed";
        mappings.push_back(std::move(mapping));
    }

    const bool manual = resolution.manual;
    std::string unknown;
    if (resolution.width_unconfirmed) unknown = "width";
    if (resolution.type_unconfirmed) {
        if (!unknown.empty()) unknown += ",";
        unknown += "type";
    }
    if (!resolution.unknown_reasons.empty()) {
        if (!unknown.empty()) unknown += ",";
        unknown += resolution.unknown_reasons;
    }
    if (unknown.empty()) unknown = "none";

    const char* cleanup = resolution.cleanup == CleanupOwner::Callee
                              ? "Callee"
                              : (resolution.cleanup == CleanupOwner::Caller
                                     ? "Caller"
                                     : "Unknown");
    std::string text;
    text += "// " + hex32(static_cast<u32>(ea)) + " " + symbol + "\n";
    text += "// Body ABI skeleton: status=";
    text += manual ? "manual_group" : "auto_body";
    text += " manual=";
    text += manual ? "yes" : "no";
    text += " manual_group=";
    text += manual ? resolution.manual_group : "none";
    if (resolution.inherited) {
        text += " inherited_from=" +
                hex32(static_cast<u32>(resolution.inherited_from));
    }
    text += "\n";
    text += "// cleanup=";
    text += cleanup;
    text += " ret_imm=" + std::to_string(resolution.ret_imm_bytes);
    text += " ret_imm_unique=" +
            std::string(resolution.ret_imm_unique ? "true" : "false");
    text += " no_ret=" + std::string(resolution.no_ret ? "true" : "false");
    text += " return_unconfirmed=" +
            std::string(resolution.return_unconfirmed ? "true" : "false");
    text += " width_unconfirmed=" +
            std::string(resolution.width_unconfirmed ? "true" : "false");
    text += " type_unconfirmed=" +
            std::string(resolution.type_unconfirmed ? "true" : "false");
    text += " unknown=" + unknown;
    text += " frame=" + std::string(body_frame_name(body.frame));
    text += "\n";
    text += "// params: ";
    if (mappings.empty()) {
        text += "none";
    } else {
        for (std::size_t i = 0; i < mappings.size(); ++i) {
            if (i != 0) text += "; ";
            text += mappings[i];
        }
    }
    text += "\n";
    text += "// Placeholder only: return type unconfirmed, no function logic.\n";
    text += "std::uint32_t guest_fn_" + hex8(static_cast<u32>(ea)) + "(";
    std::size_t param_index = 0;
    const auto append_param = [&](const char* type, const std::string& name) {
        if (param_index != 0) text += ", ";
        ++param_index;
        text += std::string(type) + " " + name;
    };
    if (resolution.ecx) append_param("std::uint32_t", "ecx_arg");
    if (resolution.edx) append_param("std::uint32_t", "edx_arg");
    if (resolution.eax) append_param("std::uint32_t", "eax_arg");
    if (resolution.ebx) append_param("std::uint32_t", "ebx_arg");
    if (resolution.esi) append_param("std::uint32_t", "esi_arg");
    if (resolution.edi) append_param("std::uint32_t", "edi_arg");
    for (u8 i = 0; i < st0_count; ++i) {
        append_param("double",
                     "st" + std::to_string(st0_count - 1u - i) + "_arg");
    }
    for (const BodyStackArg& arg : stack_params) {
        const char* type = arg.width_bits > 32 ? "std::uint64_t"
                                               : "std::uint32_t";
        append_param(type, "arg" + std::to_string(arg.stack_off / 4u));
    }
    text += ")\n{\n";
    text += "    return {};\n";
    text += "}\n\n";
    return text;
}

}  // namespace age::engine::abi
