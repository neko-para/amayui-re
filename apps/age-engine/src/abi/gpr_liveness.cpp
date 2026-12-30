#include "abi/gpr_liveness.h"

#include <cstddef>
#include <vector>

#include "analysis/emit_util.h"

namespace age::engine::abi {
namespace {

using codegen::Gpr32;
using codegen::MemOperand;
using codegen::Op;
using codegen::Operand;
using codegen::OperandKind;
using codegen::Reg;
using codegen::detail::gpr_bit;
using codegen::RegClass;

std::uint8_t reg_mask_bit(Reg reg) noexcept {
    switch (reg.cls) {
        case RegClass::Gpr8:
            // 0..3 = AL,CL,DL,BL; 4..7 = AH,CH,DH,BH -> owning EAX..EBX (0..3).
            return static_cast<std::uint8_t>(1u << (reg.index & 3u));
        case RegClass::Gpr16:
        case RegClass::Gpr32:
            return static_cast<std::uint8_t>(1u << (reg.index & 7u));
        default:
            return 0;
    }
}

void add_read_reg(GprRW& rw, Reg reg) noexcept {
    rw.read = static_cast<std::uint8_t>(rw.read | reg_mask_bit(reg));
}

void add_read_mem(GprRW& rw, const MemOperand& m) noexcept {
    if (m.has_base) add_read_reg(rw, m.base);
    if (m.has_index) add_read_reg(rw, m.index);
}

void add_read_operand(GprRW& rw, const Operand& op) noexcept {
    if (op.kind == OperandKind::Reg) {
        add_read_reg(rw, op.reg);
    } else if (op.kind == OperandKind::Mem) {
        add_read_mem(rw, op.mem);
    }
}

// Destination operand: full 32-bit GPR write -> `write` (kill);
// 8/16-bit partial write -> `read` (old upper bits preserved, no kill);
// memory destination -> only base/index address registers are read.
void add_write_dest(GprRW& rw, const Operand& op) noexcept {
    if (op.kind == OperandKind::Mem) {
        add_read_mem(rw, op.mem);
        return;
    }
    if (op.kind != OperandKind::Reg) return;
    if (op.reg.cls == RegClass::Gpr32) {
        if (op.width_bits == 0 || op.width_bits == 32) {
            rw.write = static_cast<std::uint8_t>(rw.write | reg_mask_bit(op.reg));
        } else {
            rw.read = static_cast<std::uint8_t>(rw.read | reg_mask_bit(op.reg));
        }
    } else if (op.reg.cls == RegClass::Gpr8 || op.reg.cls == RegClass::Gpr16) {
        rw.read = static_cast<std::uint8_t>(rw.read | reg_mask_bit(op.reg));
    }
}

bool is_same_gpr32_pair(const Operand& a, const Operand& b) noexcept {
    return a.kind == OperandKind::Reg && b.kind == OperandKind::Reg &&
           a.reg.cls == RegClass::Gpr32 && b.reg.cls == RegClass::Gpr32 &&
           a.reg.index == b.reg.index &&
           (a.width_bits == 0 || a.width_bits == 32) &&
           (b.width_bits == 0 || b.width_bits == 32);
}

}  // namespace

GprRW gpr_rw_of(const codegen::DecodedInsn& insn) noexcept {
    GprRW rw;
    const auto& op0 = insn.operands[0];
    const auto& op1 = insn.operands[1];
    const auto& op2 = insn.operands[2];

    switch (insn.op) {
        case Op::Nop:
        case Op::Int3:
            return rw;

        // Pure destination writes (main source of kills).
        case Op::Mov:
        case Op::Movzx:
        case Op::Movsx:
        case Op::Lea:
            if (insn.operand_count >= 2) add_read_operand(rw, op1);
            if (insn.operand_count >= 1) add_write_dest(rw, op0);
            return rw;

        case Op::Pop:
            rw.read = static_cast<std::uint8_t>(rw.read | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            if (insn.operand_count >= 1) add_write_dest(rw, op0);
            rw.write = static_cast<std::uint8_t>(rw.write | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            return rw;

        case Op::Push:
            rw.read = static_cast<std::uint8_t>(rw.read | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            rw.write = static_cast<std::uint8_t>(rw.write | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            return rw;

        case Op::Leave:
            rw.read = static_cast<std::uint8_t>(rw.read | gpr_bit(static_cast<u8>(Gpr32::Ebp)));
            rw.write = static_cast<std::uint8_t>(
                rw.write | gpr_bit(static_cast<u8>(Gpr32::Esp)) | gpr_bit(static_cast<u8>(Gpr32::Ebp)));
            return rw;

        case Op::Ret:
            rw.read = static_cast<std::uint8_t>(rw.read | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            rw.write = static_cast<std::uint8_t>(rw.write | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            return rw;

        // Self-zeroing idioms: xor r32, r32 / sub r32, r32 -> pure write.
        case Op::Xor:
        case Op::Sub:
            if (insn.operand_count >= 2 && is_same_gpr32_pair(op0, op1)) {
                rw.write = reg_mask_bit(op0.reg);
                return rw;
            }
            if (insn.operand_count >= 2) add_read_operand(rw, op1);
            if (insn.operand_count >= 1) {
                add_read_operand(rw, op0);
                add_write_dest(rw, op0);
            }
            return rw;

        // Read-modify-write ALU ops.
        case Op::Add:
        case Op::Adc:
        case Op::Sbb:
        case Op::And:
        case Op::Or:
        case Op::Sar:
        case Op::Shr:
        case Op::Shl:
        case Op::Rol:
        case Op::Ror:
        case Op::Rcr:
            if (insn.operand_count >= 2) add_read_operand(rw, op1);
            if (insn.operand_count >= 1) {
                add_read_operand(rw, op0);
                add_write_dest(rw, op0);
            }
            return rw;

        case Op::Shld:
        case Op::Shrd:
            if (insn.operand_count >= 3) add_read_operand(rw, op2);
            if (insn.operand_count >= 2) add_read_operand(rw, op1);
            if (insn.operand_count >= 1) {
                add_read_operand(rw, op0);
                add_write_dest(rw, op0);
            }
            return rw;

        case Op::Inc:
        case Op::Dec:
        case Op::Neg:
        case Op::Not:
        case Op::Bswap:
            if (insn.operand_count >= 1) {
                add_read_operand(rw, op0);
                add_write_dest(rw, op0);
            }
            return rw;

        case Op::Cmp:
        case Op::Test:
        case Op::Bt:
            if (insn.operand_count >= 2) add_read_operand(rw, op1);
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            return rw;

        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
            if (insn.operand_count >= 2) add_read_operand(rw, op1);
            if (insn.operand_count >= 1) {
                add_read_operand(rw, op0);
                add_write_dest(rw, op0);
            }
            return rw;

        case Op::Cdq:
            rw.read = gpr_bit(static_cast<u8>(Gpr32::Eax));
            rw.write = gpr_bit(static_cast<u8>(Gpr32::Edx));
            return rw;

        case Op::Cwde:
            rw.read = gpr_bit(static_cast<u8>(Gpr32::Eax));
            rw.write = gpr_bit(static_cast<u8>(Gpr32::Eax));
            return rw;

        case Op::Cbw:
        case Op::Cwd:
            // Partial 16-bit write: preserve upper bits, do not kill.
            rw.read = gpr_bit(static_cast<u8>(Gpr32::Eax));
            if (insn.op == Op::Cwd) {
                rw.read = static_cast<std::uint8_t>(rw.read | gpr_bit(static_cast<u8>(Gpr32::Edx)));
            }
            return rw;

        case Op::Mul:
            rw.read = gpr_bit(static_cast<u8>(Gpr32::Eax));
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            if (insn.operand_width_bits == 32) {
                rw.write = static_cast<std::uint8_t>(
                    gpr_bit(static_cast<u8>(Gpr32::Eax)) | gpr_bit(static_cast<u8>(Gpr32::Edx)));
            } else {
                rw.read = static_cast<std::uint8_t>(
                    rw.read | gpr_bit(static_cast<u8>(Gpr32::Edx)));
            }
            return rw;

        case Op::Imul:
            if (insn.operand_count == 1) {
                rw.read = gpr_bit(static_cast<u8>(Gpr32::Eax));
                add_read_operand(rw, op0);
                if (insn.operand_width_bits == 32) {
                    rw.write = static_cast<std::uint8_t>(
                        gpr_bit(static_cast<u8>(Gpr32::Eax)) | gpr_bit(static_cast<u8>(Gpr32::Edx)));
                } else {
                    rw.read = static_cast<std::uint8_t>(
                        rw.read | gpr_bit(static_cast<u8>(Gpr32::Edx)));
                }
            } else if (insn.operand_count == 2) {
                add_read_operand(rw, op0);
                add_read_operand(rw, op1);
                add_write_dest(rw, op0);
            } else if (insn.operand_count >= 3) {
                add_read_operand(rw, op1);
                add_read_operand(rw, op2);
                add_write_dest(rw, op0);
            }
            return rw;

        case Op::Div:
        case Op::Idv:
            // May trap (#DE) mid-instruction: conservatively read all inputs
            // and do not kill.
            rw.read = static_cast<std::uint8_t>(
                gpr_bit(static_cast<u8>(Gpr32::Eax)) | gpr_bit(static_cast<u8>(Gpr32::Edx)));
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            return rw;

        // Conditional write: never kill.
        case Op::Setcc:
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            return rw;

        case Op::Sahf:
            rw.read = gpr_bit(static_cast<u8>(Gpr32::Eax));
            return rw;

        case Op::Xlat:
            rw.read = static_cast<std::uint8_t>(
                gpr_bit(static_cast<u8>(Gpr32::Eax)) | gpr_bit(static_cast<u8>(Gpr32::Ebx)));
            return rw;

        case Op::Stosd:
            rw.read = static_cast<std::uint8_t>(
                gpr_bit(static_cast<u8>(Gpr32::Eax)) | gpr_bit(static_cast<u8>(Gpr32::Edi)) |
                (insn.rep != 0 ? gpr_bit(static_cast<u8>(Gpr32::Ecx)) : 0u));
            return rw;

        case Op::Jcc:
            return rw;

        case Op::Jmp:
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            return rw;

        case Op::Call:
            rw.read = static_cast<std::uint8_t>(rw.read | gpr_bit(static_cast<u8>(Gpr32::Esp)));
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            // Caller-saved registers are conservatively treated as read at a
            // call boundary (we do not assume callee ABI here).
            return rw;

        case Op::Fld:
            if (insn.operand_count >= 1) add_read_operand(rw, op0);
            return rw;

        case Op::Unclassified:
        default:
            // Conservative fallback: trust decoder's read mask, no kill.
            rw.read = insn.gpr_read_mask;
            return rw;
    }
}

GprBlockSummary summarize_block_gpr(
    std::span<const codegen::DecodedInsn> insns) noexcept {
    GprBlockSummary summary;
    for (const auto& insn : insns) {
        const GprRW rw = gpr_rw_of(insn);
        summary.use = static_cast<std::uint8_t>(
            summary.use | (rw.read & static_cast<std::uint8_t>(~summary.def)));
        summary.def = static_cast<std::uint8_t>(summary.def | rw.write);
    }
    return summary;
}

std::uint8_t compute_entry_live_in(
    std::span<const GprBlockSummary> blocks,
    std::size_t entry_index) {
    if (entry_index >= blocks.size()) return 0;

    const std::size_t n = blocks.size();
    std::vector<std::vector<std::size_t>> preds(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (const std::size_t s : blocks[i].succs) {
            if (s < n) preds[s].push_back(i);
        }
    }

    std::vector<std::uint8_t> live_in(n, 0);
    std::vector<std::size_t> work;
    work.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        work.push_back(i);
    }

    std::size_t cursor = 0;
    while (cursor < work.size()) {
        const std::size_t b = work[cursor++];
        std::uint8_t live_out = 0;
        for (const std::size_t s : blocks[b].succs) {
            if (s < n) {
                live_out = static_cast<std::uint8_t>(live_out | live_in[s]);
            }
        }
        const std::uint8_t li = static_cast<std::uint8_t>(
            blocks[b].use |
            (live_out & static_cast<std::uint8_t>(~blocks[b].def)));
        if (li != live_in[b]) {
            live_in[b] = li;
            for (const std::size_t p : preds[b]) {
                work.push_back(p);
            }
        }
    }

    return live_in[entry_index];
}

}  // namespace age::engine::abi
