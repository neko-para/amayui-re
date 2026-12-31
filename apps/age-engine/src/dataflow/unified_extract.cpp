#include "dataflow/unified_extract.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string_view>

#include "analysis/decode.h"
#include "analysis/function_extent.h"
#include "core/text_util.h"

namespace age::engine::dataflow::unified {

using namespace age::engine::codegen;

namespace {

constexpr u32 kImageScnMemRead = 0x40000000u;
constexpr u32 kImageScnMemWrite = 0x80000000u;

const char* gpr32_name(Gpr32 g) noexcept {
    switch (g) {
    case Gpr32::Eax: return "eax";
    case Gpr32::Ecx: return "ecx";
    case Gpr32::Edx: return "edx";
    case Gpr32::Ebx: return "ebx";
    case Gpr32::Esp: return "esp";
    case Gpr32::Ebp: return "ebp";
    case Gpr32::Esi: return "esi";
    case Gpr32::Edi: return "edi";
    }
    return "gpr";
}

bool is_seh_segment(const DecodedInsn& insn, const MemOperand& mem) noexcept {
    return mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs ||
           insn.seg_override == SegOverride::Fs || insn.seg_override == SegOverride::Gs;
}

bool is_string_movsd(const DecodedInsn& insn) noexcept {
    return insn.op == Op::Unclassified && !insn.fp_or_vector &&
           insn.operand_count == 0 && insn.mnemonic == "movsd";
}

std::optional<Gpr32> as_gpr32(const Reg& r) noexcept {
    if (r.cls == RegClass::Gpr32 && r.index < 8) {
        return static_cast<Gpr32>(r.index);
    }
    return std::nullopt;
}

std::optional<Gpr32> reg_to_parent_gpr32(const Reg& r) noexcept {
    if (r.cls == RegClass::Gpr32 && r.index < 8) {
        return static_cast<Gpr32>(r.index);
    }
    if (r.cls == RegClass::Gpr16 && r.index < 8) {
        return static_cast<Gpr32>(r.index);
    }
    if (r.cls == RegClass::Gpr8 && r.index < 8) {
        return static_cast<Gpr32>(r.index < 4 ? r.index : r.index - 4);
    }
    return std::nullopt;
}

u8 width_bytes_from_bits(u8 bits) noexcept {
    if (bits <= 8) return 1;
    if (bits <= 16) return 2;
    if (bits <= 32) return 4;
    return 8;
}

std::int64_t sign_extend_imm(u64 imm, u8 width_bits) noexcept {
    if (width_bits == 0 || width_bits >= 64) {
        return static_cast<std::int64_t>(imm);
    }
    const u64 sign_bit = u64{1} << (width_bits - 1);
    const u64 mask = (u64{1} << width_bits) - 1;
    const u64 v = imm & mask;
    if (v & sign_bit) {
        return static_cast<std::int64_t>(v | ~mask);
    }
    return static_cast<std::int64_t>(v);
}

std::span<const u8> pe_bytes_at(const loader::PeImage& image, guest_ea ea) {
    if (ea < image.image_base) return {};
    const u32 rva = ea - image.image_base;
    const loader::PeSection* sec = image.section_of_rva(rva);
    if (!sec) return {};
    const u32 offset_in_sec = rva - sec->va;
    const u32 vis_size = std::min(sec->vsize, sec->raw_size);
    if (offset_in_sec >= vis_size) return {};
    u32 file_off = 0;
    if (!image.rva_to_file_offset(rva, &file_off)) return {};
    if (file_off >= image.bytes.size()) return {};
    const std::size_t avail = std::min<std::size_t>(
        vis_size - offset_in_sec, image.bytes.size() - file_off);
    return {image.bytes.data() + file_off, avail};
}

std::vector<ExtractRange> merge_ranges(std::vector<ExtractRange> ranges) {
    std::vector<ExtractRange> out;
    std::vector<ExtractRange> filtered;
    filtered.reserve(ranges.size());
    for (const auto& r : ranges) {
        if (r.begin < r.end) filtered.push_back(r);
    }
    std::sort(filtered.begin(), filtered.end(),
              [](const ExtractRange& a, const ExtractRange& b) {
                  if (a.begin != b.begin) return a.begin < b.begin;
                  return a.end < b.end;
              });
    for (const auto& r : filtered) {
        if (out.empty() || r.begin > out.back().end) {
            out.push_back(r);
        } else {
            out.back().end = std::max(out.back().end, r.end);
        }
    }
    return out;
}

bool ea_in_ranges(const std::vector<ExtractRange>& ranges, guest_ea ea) noexcept {
    for (const auto& r : ranges) {
        if (ea >= r.begin && ea < r.end) return true;
        if (ea < r.begin) break;
    }
    return false;
}

std::string format_hex(guest_ea ea) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", ea);
    return buf;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool is_file_missing(const std::string& path) {
    std::error_code ec;
    return !std::filesystem::exists(path, ec);
}

// Local index range guard fact for a GPR32 register.
struct RangeGuard {
    bool nonneg = false;
    bool has_upper = false;
    u64 upper_inclusive = 0;  // valid when has_upper == true (idx <= upper_inclusive)

    void clear() noexcept {
        nonneg = false;
        has_upper = false;
        upper_inclusive = 0;
    }
};

struct BlockEnvState {
    std::array<VarId, 8> regs{};
    std::array<std::optional<u32>, 8> consts{};
    std::array<RangeGuard, 8> guards{};
    std::optional<std::int64_t> esp_delta;  // relative to entry ESP if known
    // v2.2: 6-bit RegArgMask tracking per-block register state for calls.
    u8 unmodified_entry_regs = 0;   // still unmodified from entry (passthrough)
    u8 assigned_regs = 0;           // explicitly assigned by caller
    u8 clobbered_regs = 0;          // clobbered by a prior call on some path

    BlockEnvState() {
        regs.fill(kInvalidVar);
    }
};

struct FlagCompareFact {
    enum class Kind : u8 { None = 0, TestSelf, CmpImm };
    Kind kind = Kind::None;
    u8 gpr = 0;
    u32 imm = 0;
};

struct EdgeGuardFact {
    bool valid = false;
    u8 gpr = 0;
    bool set_nonneg = false;
    bool set_upper = false;
    u64 upper_inclusive = 0;
};

void apply_edge_guard(BlockEnvState& st, const EdgeGuardFact& gf) noexcept {
    if (!gf.valid || gf.gpr >= 8) return;
    if (gf.set_nonneg) st.guards[gf.gpr].nonneg = true;
    if (gf.set_upper) {
        if (!st.guards[gf.gpr].has_upper ||
            gf.upper_inclusive < st.guards[gf.gpr].upper_inclusive) {
            st.guards[gf.gpr].has_upper = true;
            st.guards[gf.gpr].upper_inclusive = gf.upper_inclusive;
        }
    }
}

std::optional<ArithOp> op_to_arith_op(Op op) noexcept {
    switch (op) {
    case Op::Add:
    case Op::Adc:
    case Op::Inc:  return ArithOp::Add;
    case Op::Sub:
    case Op::Sbb:
    case Op::Dec:  return ArithOp::Sub;
    case Op::Mul:
    case Op::Imul: return ArithOp::Mul;
    case Op::Div:
    case Op::Idv:  return ArithOp::Div;
    case Op::And:  return ArithOp::And;
    case Op::Or:   return ArithOp::Or;
    case Op::Xor:  return ArithOp::Xor;
    case Op::Shl:  return ArithOp::Shl;
    case Op::Shr:  return ArithOp::Shr;
    case Op::Sar:  return ArithOp::Sar;
    case Op::Not:  return ArithOp::Not;
    case Op::Neg:  return ArithOp::Neg;
    default:       return std::nullopt;
    }
}

// Compute AccessOffset for a decoded memory operand using local range guards.
AccessOffset compute_access_offset(const MemOperand& mem,
                                   const BlockEnvState& state,
                                   bool is_lea_unused = false) noexcept {
    (void)is_lea_unused;
    const std::int64_t disp = mem.has_disp ? mem.disp : 0;
    if (!mem.has_index) {
        return AccessOffset::make_const(disp);
    }
    const u64 s = (mem.scale == 0) ? 1u : static_cast<u64>(mem.scale);
    const auto idx_opt = as_gpr32(mem.index);
    if (idx_opt.has_value()) {
        const u8 idx = static_cast<u8>(*idx_opt);
        const auto& g = state.guards[idx];
        // If index is a known constant, return exact Const(disp + c * s).
        if (state.consts[idx].has_value()) {
            const std::int64_t c = static_cast<std::int64_t>(*state.consts[idx]);
            return AccessOffset::make_const(
                add_i64_wrap(disp, c * static_cast<std::int64_t>(s)));
        }
        if (g.nonneg && g.has_upper) {
            constexpr u64 kMaxPos = static_cast<u64>(std::numeric_limits<std::int64_t>::max());
            if (s <= kMaxPos && g.upper_inclusive <= kMaxPos / s) {
                const u64 span = g.upper_inclusive * s;
                if (disp >= 0 && static_cast<u64>(disp) <= kMaxPos - span) {
                    return AccessOffset::make_strided_range(
                        disp, s, true, disp + static_cast<std::int64_t>(span));
                }
                if (disp < 0 && span <= kMaxPos) {
                    const std::int64_t max_c =
                        add_i64_wrap(disp, static_cast<std::int64_t>(span));
                    if (max_c >= disp) {
                        return AccessOffset::make_strided_range(disp, s, true, max_c);
                    }
                }
            }
            return AccessOffset::make_strided_range(disp, s, false, 0);
        }
        if (g.nonneg) {
            return AccessOffset::make_strided_range(disp, s, false, 0);
        }
    }
    return (s >= 2) ? AccessOffset::make_congruent(disp, s)
                    : AccessOffset::make_any();
}

void merge_unlocked_abi(AbiSummary& dst, const AbiSummary& ext) noexcept {
    if (!dst.locks.reg_arg_mask) {
        dst.reg_arg_mask = static_cast<emit::RegArgMask>(
            static_cast<u8>(dst.reg_arg_mask) | static_cast<u8>(ext.reg_arg_mask));
    }
    if (!dst.locks.stack_arg_bytes && dst.stack_arg_bytes.kind == StackArgKind::Unset) {
        dst.stack_arg_bytes = ext.stack_arg_bytes;
    }
    if (!dst.locks.ret_bytes && dst.ret_bytes.kind == RetBytesKind::Unset) {
        dst.ret_bytes = ext.ret_bytes;
    }
    if (!dst.locks.cleanup && dst.cleanup == CleanupLat::Unset) {
        dst.cleanup = ext.cleanup;
    }
    if (!dst.locks.noreturn && dst.noreturn == NoReturnLat::Unset) {
        dst.noreturn = ext.noreturn;
    }
    if (!dst.locks.return_kind && dst.return_kind == ReturnKindLat::Unset) {
        dst.return_kind = ext.return_kind;
    }
}

bool is_callee_saved_gpr(Gpr32 g) noexcept {
    return g == Gpr32::Ebx || g == Gpr32::Esi || g == Gpr32::Edi;
}

AbiSummary extract_initial_abi(
    const ExtractCfg& cfg,
    const CodeBytesReader& reader,
    const std::map<guest_ea, const SwitchTableFact*>& switch_by_site,
    const std::set<guest_ea>* eh_runtime_eas = nullptr) {
    AbiSummary out;
    const std::size_t nblocks = cfg.blocks.size();
    if (nblocks == 0) return out;

    // Decode each block's instructions once for ABI scanning and collect
    // callee-saved save/restore evidence (v2.2 §1.3(c)):
    //   1. push/pop pairs for ebx/esi/edi
    //   2. stack-slot save/restore: mov [ebp+disp], r / mov r, [ebp+disp]
    //      and mov [esp+disp], r / mov r, [esp+disp]
    //   3. EH prologue/epilogue frame protection (fs: segment access, or
    //      call/jmp to a known crt_eh_runtime helper from host-overrides.tsv)
    std::vector<std::vector<DecodedInsn>> block_insns(nblocks);
    u8 popped_callee_saved = 0;
    std::map<std::int64_t, u8> restored_ebp_slots;
    std::map<std::int64_t, u8> restored_esp_slots;
    bool has_eh_frame = false;

    for (std::size_t b = 0; b < nblocks; ++b) {
        block_insns[b].reserve(cfg.blocks[b].insn_eas.size());
        for (guest_ea ea : cfg.blocks[b].insn_eas) {
            const auto bytes = reader(ea);
            if (bytes.empty()) continue;
            const DecodeResult dr = decode_instruction(bytes, ea);
            if (!dr.ok()) continue;
            const DecodedInsn& insn = *dr.insn;

            // Detect SEH segment usage (inline FS:[0] frame registration).
            if (insn.seg_override == SegOverride::Fs) {
                has_eh_frame = true;
            }
            for (u8 i = 0; i < insn.operand_count; ++i) {
                if (insn.operands[i].kind == OperandKind::Mem &&
                    insn.operands[i].mem.segment == SegOverride::Fs) {
                    has_eh_frame = true;
                }
            }
            // Detect call/jmp to EH runtime prologue/epilogue helpers.
            if ((insn.op == Op::Call || insn.op == Op::Jmp) &&
                insn.branch == BranchKind::Direct &&
                insn.branch_target.has_value() && eh_runtime_eas != nullptr &&
                eh_runtime_eas->count(*insn.branch_target) != 0) {
                has_eh_frame = true;
            }
            if (insn.op == Op::Pop && insn.operand_count >= 1 &&
                insn.operands[0].kind == OperandKind::Reg) {
                if (auto g = as_gpr32(insn.operands[0].reg);
                    g.has_value() && is_callee_saved_gpr(*g)) {
                    popped_callee_saved |= static_cast<u8>(reg_arg_bit(*g));
                }
            }
            if (insn.op == Op::Mov && !insn.fp_or_vector &&
                insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg) {
                const auto dg = as_gpr32(insn.operands[0].reg);
                // Stack-slot restore (EBP-based): only accept local slots (disp < 0),
                // rejecting parameter slots ([ebp+8]...) and saved EBP ([ebp+0]).
                // ESP-based restores are collected below using entry-relative esp_delta.
                if (dg.has_value() && is_callee_saved_gpr(*dg) &&
                    insn.operands[1].kind == OperandKind::Mem &&
                    !is_seh_segment(insn, insn.operands[1].mem)) {
                    const MemOperand& m = insn.operands[1].mem;
                    if (m.has_base && !m.has_index) {
                        const auto bg = as_gpr32(m.base);
                        const std::int64_t disp = m.has_disp ? m.disp : 0;
                        const u8 bit = static_cast<u8>(reg_arg_bit(*dg));
                        if (bg == Gpr32::Ebp && disp < 0) {
                            restored_ebp_slots[disp] |= bit;
                        }
                    }
                }
            }
            block_insns[b].push_back(insn);
        }
    }
    const bool eh_callee_saved_exempt = has_eh_frame;

    // Pre-pass: compute entry-relative esp_delta per reachable block so that
    // ESP-based callee-saved stack-slot restores can be normalized to
    // entry-relative slot offsets (disp + esp_delta).
    {
        std::vector<bool> esp_vis(nblocks, false);
        std::vector<std::optional<std::int64_t>> esp_in(nblocks);
        std::vector<std::size_t> esp_q;
        std::vector<bool> esp_inq(nblocks, false);
        esp_vis[0] = true;
        esp_in[0] = 0;
        esp_q.push_back(0);
        esp_inq[0] = true;
        std::size_t esp_iter = 0;
        const std::size_t esp_max = nblocks * 16 + 64;
        while (!esp_q.empty() && esp_iter < esp_max) {
            ++esp_iter;
            const std::size_t b = esp_q.front();
            esp_q.erase(esp_q.begin());
            esp_inq[b] = false;
            std::optional<std::int64_t> d = esp_in[b];
            for (const DecodedInsn& insn : block_insns[b]) {
                if (insn.op == Op::Push && insn.operand_count >= 1) {
                    if (d.has_value()) *d -= 4;
                } else if (insn.op == Op::Pop && insn.operand_count >= 1) {
                    if (d.has_value()) *d += 4;
                } else if ((insn.op == Op::Add || insn.op == Op::Sub) &&
                           insn.operand_count >= 2 &&
                           insn.operands[0].kind == OperandKind::Reg &&
                           as_gpr32(insn.operands[0].reg) == Gpr32::Esp &&
                           insn.operands[1].kind == OperandKind::Imm) {
                    const std::int64_t imm = sign_extend_imm(
                        insn.operands[1].imm, insn.operands[1].imm_width_bits);
                    if (d.has_value()) {
                        *d = add_i64_wrap(*d, (insn.op == Op::Add) ? imm : -imm);
                    }
                }
            }
            for (std::size_t s : cfg.blocks[b].succs) {
                if (s >= nblocks) continue;
                bool ch = false;
                if (!esp_vis[s]) {
                    esp_vis[s] = true;
                    esp_in[s] = d;
                    ch = true;
                } else if (esp_in[s].has_value() && esp_in[s] != d) {
                    esp_in[s] = std::nullopt;
                    ch = true;
                }
                if (ch && !esp_inq[s]) {
                    esp_inq[s] = true;
                    esp_q.push_back(s);
                }
            }
        }
        for (std::size_t b = 0; b < nblocks; ++b) {
            if (!esp_vis[b] || !esp_in[b].has_value()) continue;
            std::int64_t d = *esp_in[b];
            for (const DecodedInsn& insn : block_insns[b]) {
                if (insn.op == Op::Mov && !insn.fp_or_vector &&
                    insn.operand_count >= 2 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[1].kind == OperandKind::Mem &&
                    !is_seh_segment(insn, insn.operands[1].mem)) {
                    const auto dg = as_gpr32(insn.operands[0].reg);
                    const MemOperand& m = insn.operands[1].mem;
                    if (dg.has_value() && is_callee_saved_gpr(*dg) &&
                        m.has_base && !m.has_index &&
                        as_gpr32(m.base) == Gpr32::Esp) {
                        const std::int64_t disp = m.has_disp ? m.disp : 0;
                        const std::int64_t entry_off = add_i64_wrap(d, disp);
                        restored_esp_slots[entry_off] |=
                            static_cast<u8>(reg_arg_bit(*dg));
                    }
                }
                if (insn.op == Op::Push && insn.operand_count >= 1) {
                    d -= 4;
                } else if (insn.op == Op::Pop && insn.operand_count >= 1) {
                    d += 4;
                } else if ((insn.op == Op::Add || insn.op == Op::Sub) &&
                           insn.operand_count >= 2 &&
                           insn.operands[0].kind == OperandKind::Reg &&
                           as_gpr32(insn.operands[0].reg) == Gpr32::Esp &&
                           insn.operands[1].kind == OperandKind::Imm) {
                    const std::int64_t imm = sign_extend_imm(
                        insn.operands[1].imm, insn.operands[1].imm_width_bits);
                    d = add_i64_wrap(d, (insn.op == Op::Add) ? imm : -imm);
                }
            }
        }
    }

    // Forward reachability & must-written register tracking from entry block 0.
    std::vector<bool> visited(nblocks, false);
    std::vector<u8> in_written(nblocks, 0);
    std::vector<std::optional<std::int64_t>> in_esp_delta(nblocks);
    std::vector<std::optional<std::int64_t>> in_ebp_delta(nblocks);
    std::vector<std::size_t> worklist;
    std::vector<bool> in_q(nblocks, false);

    visited[0] = true;
    in_written[0] = 0;
    in_esp_delta[0] = 0;
    worklist.push_back(0);
    in_q[0] = true;

    u8 reg_arg_bits = 0;
    std::uint64_t max_stack_arg_end = 0;
    bool has_reachable_ret = false;
    bool has_tail_call = false;
    bool any_ret_wrote_eax = false;
    bool first_ret_seen = false;
    u16 first_ret_bytes = 0;
    bool ret_conflict = false;

    std::size_t iter = 0;
    const std::size_t max_iters = nblocks * 16 + 64;
    while (!worklist.empty() && iter < max_iters) {
        ++iter;
        const std::size_t b = worklist.front();
        worklist.erase(worklist.begin());
        in_q[b] = false;

        u8 written = in_written[b];
        std::optional<std::int64_t> esp_delta = in_esp_delta[b];
        std::optional<std::int64_t> ebp_delta = in_ebp_delta[b];

        auto note_read_reg = [&](const Reg& r) {
            if (auto g = reg_to_parent_gpr32(r); g.has_value()) {
                const u8 bit = static_cast<u8>(reg_arg_bit(*g));
                if (bit != 0 && (written & bit) == 0) {
                    reg_arg_bits |= bit;
                }
            }
        };
        auto note_write_gpr32 = [&](Gpr32 g) {
            const u8 bit = static_cast<u8>(reg_arg_bit(g));
            if (bit != 0) written |= bit;
        };
        auto note_mem_addr_regs = [&](const MemOperand& m) {
            if (m.has_base) {
                if (auto bg = as_gpr32(m.base); bg.has_value()) {
                    if (*bg != Gpr32::Esp && *bg != Gpr32::Ebp) {
                        note_read_reg(m.base);
                    }
                }
            }
            if (m.has_index) {
                note_read_reg(m.index);
            }
        };
        auto note_mem_read = [&](const DecodedInsn& insn, const MemOperand& m, u8 width_bits) {
            if (is_seh_segment(insn, m)) return;
            const u8 w = width_bytes_from_bits(width_bits);
            if (m.has_base && !m.has_index) {
                const auto bg = as_gpr32(m.base);
                const std::int64_t disp = m.has_disp ? m.disp : 0;
                if (bg.has_value() && *bg == Gpr32::Esp && esp_delta.has_value()) {
                    const std::int64_t entry_off = add_i64_wrap(*esp_delta, disp);
                    if (entry_off >= 4) {
                        const std::uint64_t end_b =
                            static_cast<std::uint64_t>(entry_off - 4) + w;
                        if (end_b > max_stack_arg_end) max_stack_arg_end = end_b;
                    }
                    return;
                }
                if (bg.has_value() && *bg == Gpr32::Ebp) {
                    if (ebp_delta.has_value()) {
                        const std::int64_t entry_off = add_i64_wrap(*ebp_delta, disp);
                        if (entry_off >= 4) {
                            const std::uint64_t end_b =
                                static_cast<std::uint64_t>(entry_off - 4) + w;
                            if (end_b > max_stack_arg_end) max_stack_arg_end = end_b;
                        }
                    } else if (disp >= 8) {
                        const std::uint64_t end_b =
                            static_cast<std::uint64_t>(disp - 8) + w;
                        if (end_b > max_stack_arg_end) max_stack_arg_end = end_b;
                    }
                    return;
                }
            }
            note_mem_addr_regs(m);
        };
        auto read_op = [&](const DecodedInsn& insn, const Operand& op) {
            if (op.kind == OperandKind::Reg) {
                note_read_reg(op.reg);
            } else if (op.kind == OperandKind::Mem) {
                note_mem_read(insn, op.mem, op.width_bits);
            }
        };

        for (const DecodedInsn& insn : block_insns[b]) {
            if (insn.op == Op::Ret) {
                has_reachable_ret = true;
                u16 rb = 0;
                if (insn.operand_count >= 1 && insn.operands[0].kind == OperandKind::Imm) {
                    rb = static_cast<u16>(insn.operands[0].imm & 0xFFFFu);
                }
                if (!first_ret_seen) {
                    first_ret_seen = true;
                    first_ret_bytes = rb;
                } else if (rb != first_ret_bytes) {
                    ret_conflict = true;
                }
                if ((written & static_cast<u8>(emit::RegArgMask::Eax)) != 0) {
                    any_ret_wrote_eax = true;
                }
                continue;
            }
            if (insn.op == Op::Push && insn.operand_count >= 1) {
                const Operand& op0 = insn.operands[0];
                if (op0.kind == OperandKind::Reg) {
                    const auto g = as_gpr32(op0.reg);
                    if (g.has_value() && is_callee_saved_gpr(*g)) {
                        const u8 bit = static_cast<u8>(reg_arg_bit(*g));
                        if (((popped_callee_saved & bit) != 0 ||
                             eh_callee_saved_exempt) &&
                            (written & bit) == 0) {
                            // Callee-saved prologue push/pop or EH frame save:
                            // not a register argument (still does NOT mark
                            // `written`, so any subsequent read before write
                            // is still counted as reg_arg_mask).
                        } else {
                            note_read_reg(op0.reg);
                        }
                    } else if (!g.has_value() ||
                               (*g != Gpr32::Esp && *g != Gpr32::Ebp)) {
                        note_read_reg(op0.reg);
                    }
                } else if (op0.kind == OperandKind::Mem) {
                    note_mem_read(insn, op0.mem, op0.width_bits);
                }
                if (esp_delta.has_value()) *esp_delta -= 4;
                continue;
            }
            if (insn.op == Op::Pop && insn.operand_count >= 1) {
                const Operand& op0 = insn.operands[0];
                if (op0.kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(op0.reg); g.has_value()) {
                        note_write_gpr32(*g);
                    }
                } else if (op0.kind == OperandKind::Mem && !is_seh_segment(insn, op0.mem)) {
                    note_mem_addr_regs(op0.mem);
                }
                if (esp_delta.has_value()) *esp_delta += 4;
                continue;
            }
            // Self-zeroing idioms: xor r, r / sub r, r (do NOT read r).
            if ((insn.op == Op::Xor || insn.op == Op::Sub) &&
                insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Reg &&
                insn.operands[0].reg == insn.operands[1].reg) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    note_write_gpr32(*g);
                }
                continue;
            }
            if (insn.op == Op::Mov && insn.operand_count >= 2) {
                if (insn.fp_or_vector) continue;
                const Operand& op0 = insn.operands[0];
                const Operand& op1 = insn.operands[1];
                if (op0.kind == OperandKind::Reg && op1.kind == OperandKind::Reg &&
                    as_gpr32(op0.reg) == Gpr32::Ebp && as_gpr32(op1.reg) == Gpr32::Esp) {
                    ebp_delta = esp_delta;
                    continue;
                }
                // v2.2: Callee-saved stack-slot save:
                //   mov [ebp+disp], r / mov r, [ebp+disp]
                //   mov [esp+disp], r / mov r, [esp+disp]
                // for r in {ebx, esi, edi} before r is written.
                bool is_callee_saved_slot_save = false;
                if (op0.kind == OperandKind::Mem && op1.kind == OperandKind::Reg &&
                    !is_seh_segment(insn, op0.mem)) {
                    const auto sg = as_gpr32(op1.reg);
                    const MemOperand& m = op0.mem;
                    if (sg.has_value() && is_callee_saved_gpr(*sg) &&
                        m.has_base && !m.has_index) {
                        const u8 bit = static_cast<u8>(reg_arg_bit(*sg));
                        const auto bg = as_gpr32(m.base);
                        const std::int64_t disp = m.has_disp ? m.disp : 0;
                        if ((written & bit) == 0) {
                            if (bg == Gpr32::Ebp && disp < 0) {
                                auto rit = restored_ebp_slots.find(disp);
                                if (rit != restored_ebp_slots.end() &&
                                    (rit->second & bit) != 0) {
                                    is_callee_saved_slot_save = true;
                                }
                            } else if (bg == Gpr32::Esp && esp_delta.has_value()) {
                                const std::int64_t entry_off =
                                    add_i64_wrap(*esp_delta, disp);
                                auto rit = restored_esp_slots.find(entry_off);
                                if (rit != restored_esp_slots.end() &&
                                    (rit->second & bit) != 0) {
                                    is_callee_saved_slot_save = true;
                                }
                            }
                        }
                    }
                }
                if (!is_callee_saved_slot_save) {
                    read_op(insn, op1);
                }
                if (op0.kind == OperandKind::Mem) {
                    if (!is_seh_segment(insn, op0.mem)) note_mem_addr_regs(op0.mem);
                } else if (op0.kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(op0.reg); g.has_value()) {
                        note_write_gpr32(*g);
                    }
                }
                continue;
            }
            if ((insn.op == Op::Movzx || insn.op == Op::Movsx) &&
                insn.operand_count >= 2) {
                read_op(insn, insn.operands[1]);
                if (insn.operands[0].kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                        note_write_gpr32(*g);
                    }
                }
                continue;
            }
            if (insn.op == Op::Lea && insn.operand_count >= 2 &&
                insn.operands[1].kind == OperandKind::Mem) {
                note_mem_addr_regs(insn.operands[1].mem);
                if (insn.operands[0].kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                        note_write_gpr32(*g);
                    }
                }
                continue;
            }
            if (insn.op == Op::Stosd) {
                note_read_reg({RegClass::Gpr32, static_cast<u8>(Gpr32::Eax)});
                note_read_reg({RegClass::Gpr32, static_cast<u8>(Gpr32::Edi)});
                if (insn.rep != 0) {
                    note_read_reg({RegClass::Gpr32, static_cast<u8>(Gpr32::Ecx)});
                }
                continue;
            }
            if (is_string_movsd(insn)) {
                note_read_reg({RegClass::Gpr32, static_cast<u8>(Gpr32::Esi)});
                note_read_reg({RegClass::Gpr32, static_cast<u8>(Gpr32::Edi)});
                if (insn.rep != 0) {
                    note_read_reg({RegClass::Gpr32, static_cast<u8>(Gpr32::Ecx)});
                }
                continue;
            }
            if (insn.op == Op::Call) {
                if (insn.operand_count >= 1 &&
                    (insn.operands[0].kind == OperandKind::Reg ||
                     insn.operands[0].kind == OperandKind::Mem)) {
                    read_op(insn, insn.operands[0]);
                }
                note_write_gpr32(Gpr32::Eax);
                note_write_gpr32(Gpr32::Ecx);
                note_write_gpr32(Gpr32::Edx);
                continue;
            }
            if (insn.op == Op::Jmp) {
                const bool is_switch = (switch_by_site.count(insn.ea) != 0);
                const bool is_in_cfg =
                    (insn.branch == BranchKind::Direct && insn.branch_target.has_value() &&
                     cfg.ea_to_block.count(*insn.branch_target) != 0);
                if (!is_switch && !is_in_cfg) {
                    has_tail_call = true;
                    if (insn.operand_count >= 1 &&
                        (insn.operands[0].kind == OperandKind::Reg ||
                         insn.operands[0].kind == OperandKind::Mem)) {
                        read_op(insn, insn.operands[0]);
                    }
                }
                continue;
            }
            if ((insn.op == Op::Add || insn.op == Op::Sub) &&
                insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                as_gpr32(insn.operands[0].reg) == Gpr32::Esp &&
                insn.operands[1].kind == OperandKind::Imm) {
                const std::int64_t imm = sign_extend_imm(
                    insn.operands[1].imm, insn.operands[1].imm_width_bits);
                if (esp_delta.has_value()) {
                    *esp_delta = add_i64_wrap(
                        *esp_delta, (insn.op == Op::Add) ? imm : -imm);
                }
                continue;
            }
            // General ALU / Cmp / Test / xchg instructions.
            for (u8 i = 0; i < insn.operand_count; ++i) {
                read_op(insn, insn.operands[i]);
            }
            if (insn.op != Op::Cmp && insn.op != Op::Test &&
                insn.operand_count >= 1 &&
                insn.operands[0].kind == OperandKind::Reg) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    note_write_gpr32(*g);
                }
            }
        }

        for (std::size_t s : cfg.blocks[b].succs) {
            if (s >= nblocks) continue;
            bool changed = false;
            if (!visited[s]) {
                visited[s] = true;
                in_written[s] = written;
                in_esp_delta[s] = esp_delta;
                in_ebp_delta[s] = ebp_delta;
                changed = true;
            } else {
                const u8 merged_w = static_cast<u8>(in_written[s] & written);
                if (merged_w != in_written[s]) {
                    in_written[s] = merged_w;
                    changed = true;
                }
                if (in_esp_delta[s].has_value() && in_esp_delta[s] != esp_delta) {
                    in_esp_delta[s] = std::nullopt;
                    changed = true;
                }
                if (in_ebp_delta[s].has_value() && in_ebp_delta[s] != ebp_delta) {
                    in_ebp_delta[s] = std::nullopt;
                    changed = true;
                }
            }
            if (changed && !in_q[s]) {
                in_q[s] = true;
                worklist.push_back(s);
            }
        }
    }

    out.reg_arg_mask = static_cast<emit::RegArgMask>(reg_arg_bits);
    if (max_stack_arg_end > kMaxStackArgBytes) {
        out.stack_arg_bytes = StackArgBytes::unknown();
    } else if (max_stack_arg_end > 0) {
        out.stack_arg_bytes = StackArgBytes::known(static_cast<u32>(max_stack_arg_end));
    }

    if (ret_conflict) {
        out.ret_bytes = RetBytesLat::conflict();
        out.cleanup = CleanupLat::Conflict;
    } else if (has_reachable_ret) {
        out.ret_bytes = RetBytesLat::known(first_ret_bytes);
        if (first_ret_bytes > 0) {
            out.cleanup = CleanupLat::Callee;
        } else if (out.stack_arg_bytes.kind == StackArgKind::Known &&
                   out.stack_arg_bytes.bytes > 0) {
            out.cleanup = CleanupLat::Caller;
        }
    }

    if (has_reachable_ret) {
        out.noreturn = NoReturnLat::Returns;
        if (any_ret_wrote_eax) {
            out.return_kind = ReturnKindLat::U32;
        }
    } else if (!has_tail_call) {
        out.noreturn = NoReturnLat::NoReturn;
    }

    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. PeGlobalMemoryOracle
// ---------------------------------------------------------------------------

PeGlobalMemoryOracle::PeGlobalMemoryOracle(const loader::PeImage& image,
                                           std::set<guest_ea> code_entries)
    : image_(image), code_entries_(std::move(code_entries)) {}

bool PeGlobalMemoryOracle::is_readonly(guest_ea addr) const {
    if (addr < image_.image_base) return false;
    const u32 rva = addr - image_.image_base;
    const loader::PeSection* sec = image_.section_of_rva(rva);
    if (!sec) return false;
    return (sec->characteristics & kImageScnMemRead) != 0 &&
           (sec->characteristics & kImageScnMemWrite) == 0;
}

bool PeGlobalMemoryOracle::in_pe_data_range(guest_ea addr) const {
    if (addr < image_.image_base) return false;
    const u32 rva = addr - image_.image_base;
    const loader::PeSection* sec = image_.section_of_rva(rva);
    if (!sec) return false;
    return (sec->characteristics & kImageScnMemRead) != 0;
}

std::optional<u32> PeGlobalMemoryOracle::read_u32(guest_ea addr) const {
    if (addr < image_.image_base) return std::nullopt;
    const u32 rva = addr - image_.image_base;
    u32 file_off = 0;
    if (!image_.rva_to_file_offset(rva, &file_off)) return std::nullopt;
    if (file_off > image_.bytes.size() || image_.bytes.size() - file_off < 4) {
        return std::nullopt;
    }
    return util::read_u32_le(image_.bytes.data() + file_off);
}

std::optional<u16> PeGlobalMemoryOracle::read_u16(guest_ea addr) const {
    if (addr < image_.image_base) return std::nullopt;
    const u32 rva = addr - image_.image_base;
    u32 file_off = 0;
    if (!image_.rva_to_file_offset(rva, &file_off)) return std::nullopt;
    if (file_off > image_.bytes.size() || image_.bytes.size() - file_off < 2) {
        return std::nullopt;
    }
    const u8* p = image_.bytes.data() + file_off;
    return static_cast<u16>(static_cast<u16>(p[0]) |
                            (static_cast<u16>(p[1]) << 8));
}

std::optional<u8> PeGlobalMemoryOracle::read_u8(guest_ea addr) const {
    if (addr < image_.image_base) return std::nullopt;
    const u32 rva = addr - image_.image_base;
    u32 file_off = 0;
    if (!image_.rva_to_file_offset(rva, &file_off)) return std::nullopt;
    if (file_off >= image_.bytes.size()) return std::nullopt;
    return image_.bytes[file_off];
}

bool PeGlobalMemoryOracle::in_code_entries(guest_ea addr) const {
    return code_entries_.count(addr) != 0;
}

// ---------------------------------------------------------------------------
// 2. Sidecar loaders & IAT pre-seeding
// ---------------------------------------------------------------------------

AbiSummary ImportContract::to_abi_summary() const noexcept {
    AbiSummary abi;
    if (!ok) return abi;
    const std::string conv_l = to_lower_ascii(conv);
    const u32 arg_bytes = stack_slots_to_bytes(stack_slots);
    if (!varargs) {
        abi.stack_arg_bytes = StackArgBytes::known(arg_bytes);
        abi.locks.stack_arg_bytes = true;
    } else {
        abi.stack_arg_bytes = StackArgBytes::unknown();
        abi.locks.stack_arg_bytes = true;
    }

    if (conv_l == "__stdcall" || conv_l == "stdcall") {
        abi.cleanup = CleanupLat::Callee;
        abi.locks.cleanup = true;
        abi.locks.reg_arg_mask = true;
        if (arg_bytes <= std::numeric_limits<u16>::max()) {
            abi.ret_bytes = RetBytesLat::known(static_cast<u16>(arg_bytes));
            abi.locks.ret_bytes = true;
        }
    } else if (conv_l == "__thiscall" || conv_l == "thiscall") {
        abi.cleanup = CleanupLat::Callee;
        abi.locks.cleanup = true;
        abi.reg_arg_mask = emit::RegArgMask::Ecx;
        abi.locks.reg_arg_mask = true;
        if (arg_bytes <= std::numeric_limits<u16>::max()) {
            abi.ret_bytes = RetBytesLat::known(static_cast<u16>(arg_bytes));
            abi.locks.ret_bytes = true;
        }
    } else if (conv_l == "__fastcall" || conv_l == "fastcall") {
        abi.cleanup = CleanupLat::Callee;
        abi.locks.cleanup = true;
        abi.reg_arg_mask = emit::RegArgMask::Ecx | emit::RegArgMask::Edx;
        abi.locks.reg_arg_mask = true;
        if (arg_bytes <= std::numeric_limits<u16>::max()) {
            abi.ret_bytes = RetBytesLat::known(static_cast<u16>(arg_bytes));
            abi.locks.ret_bytes = true;
        }
    } else if (conv_l == "__cdecl" || conv_l == "cdecl") {
        abi.cleanup = CleanupLat::Caller;
        abi.locks.cleanup = true;
        abi.locks.reg_arg_mask = true;
        abi.ret_bytes = RetBytesLat::known(0);
        abi.locks.ret_bytes = true;
    }
    return abi;
}

bool parse_import_contracts_tsv(const std::string& text,
                                std::map<guest_ea, ImportContract>& out,
                                std::string* error) {
    out.clear();
    std::istringstream iss(std::string(util::strip_utf8_bom(text)));
    std::string line;
    bool header_seen = false;
    while (std::getline(iss, line)) {
        const std::string_view sv = util::trim_ascii(util::trim_cr(line));
        if (sv.empty() || sv.front() == '#') continue;
        const auto cols = util::split_tabs(sv);
        if (!header_seen) {
            if (!cols.empty() && util::trim_ascii(cols[0]) == "slot_ea") {
                header_seen = true;
                continue;
            }
            header_seen = true;
        }
        if (cols.size() < 9) continue;
        u32 slot_ea = 0;
        if (!util::parse_hex_u32(util::trim_ascii(cols[0]), slot_ea)) {
            if (error) *error = "invalid slot_ea in import-contracts.tsv";
            return false;
        }
        ImportContract ic;
        ic.slot_ea = slot_ea;
        ic.dll = std::string(util::trim_ascii(cols[1]));
        ic.import_key = std::string(util::trim_ascii(cols[2]));
        ic.conv = std::string(util::trim_ascii(cols[4]));
        u8 varargs_val = 0;
        util::parse_u8(util::trim_ascii(cols[6]), varargs_val);
        ic.varargs = (varargs_val != 0);
        u8 slots = 0;
        const bool slots_ok = util::parse_u8(util::trim_ascii(cols[7]), slots);
        ic.stack_slots = slots_ok ? slots : 0;
        const std::string_view status = util::trim_ascii(cols[8]);
        ic.ok = (status == "ok") && (slots_ok || ic.varargs);
        out[slot_ea] = std::move(ic);
    }
    return true;
}

bool load_import_contracts_tsv(const std::string& path,
                               std::map<guest_ea, ImportContract>& out,
                               std::string* error) {
    std::string text;
    std::string err;
    if (!util::read_file_text(path, text, err)) {
        return util::fail(error, err);
    }
    return parse_import_contracts_tsv(text, out, error);
}

bool load_entries_v2_tsv(const std::string& path,
                         std::vector<guest_ea>& out_entries,
                         std::string* error) {
    out_entries.clear();
    std::string text;
    std::string err;
    if (!util::read_file_text(path, text, err)) {
        return util::fail(error, err);
    }
    std::set<guest_ea> seen;
    std::istringstream iss(std::string(util::strip_utf8_bom(text)));
    std::string line;
    bool header_seen = false;
    while (std::getline(iss, line)) {
        const std::string_view sv = util::trim_ascii(util::trim_cr(line));
        if (sv.empty() || sv.front() == '#') continue;
        const auto cols = util::split_tabs(sv);
        if (!header_seen && !cols.empty() && util::trim_ascii(cols[0]) == "ea") {
            header_seen = true;
            continue;
        }
        header_seen = true;
        if (cols.empty()) continue;
        u32 ea = 0;
        if (!util::parse_hex_u32(util::trim_ascii(cols[0]), ea)) continue;
        if (seen.insert(ea).second) {
            out_entries.push_back(ea);
        }
    }
    std::sort(out_entries.begin(), out_entries.end());
    return true;
}

bool load_group_ranges_tsv(const std::string& path,
                           const loader::PeImage& image,
                           GroupRangesMap& out,
                           std::string* error) {
    out.clear();
    std::string text;
    std::string err;
    if (!util::read_file_text(path, text, err)) {
        return util::fail(error, err);
    }
    std::istringstream iss(std::string(util::strip_utf8_bom(text)));
    std::string line;
    bool header_seen = false;
    while (std::getline(iss, line)) {
        const std::string_view sv = util::trim_ascii(util::trim_cr(line));
        if (sv.empty() || sv.front() == '#') continue;
        const auto cols = util::split_tabs(sv);
        if (!header_seen && !cols.empty() && util::trim_ascii(cols[0]) == "record") {
            header_seen = true;
            continue;
        }
        header_seen = true;
        if (cols.size() < 4) continue;
        const std::string_view rec = util::trim_ascii(cols[0]);
        u32 group_ea = 0;
        if (!util::parse_hex_u32(util::trim_ascii(cols[1]), group_ea)) continue;
        if (rec == "RANGE") {
            u32 begin = 0;
            u32 end = 0;
            if (util::parse_hex_u32(util::trim_ascii(cols[2]), begin) &&
                util::parse_hex_u32(util::trim_ascii(cols[3]), end) &&
                begin < end) {
                out[group_ea].push_back({begin, end});
            }
        } else if (rec == "INSN") {
            u32 insn_ea = 0;
            if (!util::parse_hex_u32(util::trim_ascii(cols[2]), insn_ea)) continue;
            const auto span = pe_bytes_at(image, insn_ea);
            if (!span.empty()) {
                const DecodeResult dec = decode_instruction(span, insn_ea);
                if (dec.ok() && dec.insn->length > 0) {
                    out[group_ea].push_back({insn_ea, insn_ea + dec.insn->length});
                }
            }
        }
    }
    return true;
}

std::size_t preseed_iat_imports(
    UnifiedProgram& program,
    const loader::PeImage& image,
    const std::map<guest_ea, ImportContract>& contracts) {
    std::set<guest_ea> seeded;
    for (const auto& imp : image.imports) {
        AbiSummary abi;
        std::string source = "override";
        if (auto it = contracts.find(imp.slot_ea); it != contracts.end()) {
            abi = it->second.to_abi_summary();
        }
        program.add_function(imp.slot_ea, abi);
        program.lock_global_slot(
            static_cast<std::int64_t>(imp.slot_ea),
            AbstractValue::make_fn_ptr({imp.slot_ea}, abi),
            4,
            std::move(source));
        seeded.insert(imp.slot_ea);
    }
    // Also pre-seed contract-only slots (e.g. synthetic tests without full PE imports).
    for (const auto& [slot_ea, ic] : contracts) {
        if (seeded.count(slot_ea) != 0) continue;
        const AbiSummary abi = ic.to_abi_summary();
        program.add_function(slot_ea, abi);
        program.lock_global_slot(
            static_cast<std::int64_t>(slot_ea),
            AbstractValue::make_fn_ptr({slot_ea}, abi),
            4,
            "override");
        seeded.insert(slot_ea);
    }
    return seeded.size();
}

bool load_optional_dataflow_overrides(const std::string& path,
                                      UnifiedProgram& program,
                                      std::string* error) {
    if (is_file_missing(path)) {
        return true;  // optional file: silently skip
    }
    std::string text;
    std::string err;
    if (!util::read_file_text(path, text, err)) {
        return util::fail(error, err);
    }
    std::istringstream iss(std::string(util::strip_utf8_bom(text)));
    std::string line;
    bool header_seen = false;
    while (std::getline(iss, line)) {
        const std::string_view sv = util::trim_ascii(util::trim_cr(line));
        if (sv.empty() || sv.front() == '#') continue;
        const auto cols = util::split_tabs(sv);
        if (!header_seen && !cols.empty() &&
            (util::trim_ascii(cols[0]) == "kind" ||
             util::trim_ascii(cols[0]) == "record")) {
            header_seen = true;
            continue;
        }
        header_seen = true;
        if (cols.size() < 2) continue;
        const std::string_view kind = util::trim_ascii(cols[0]);
        if (kind == "lock_global_fn" && cols.size() >= 3) {
            u32 slot_ea = 0;
            u32 target_ea = 0;
            if (util::parse_hex_u32(util::trim_ascii(cols[1]), slot_ea) &&
                util::parse_hex_u32(util::trim_ascii(cols[2]), target_ea)) {
                program.lock_global_slot(
                    static_cast<std::int64_t>(slot_ea),
                    AbstractValue::make_fn_ptr({target_ea}),
                    4,
                    "override");
            }
        } else if (kind == "func_abi" && cols.size() >= 6) {
            u32 func_ea = 0;
            if (!util::parse_hex_u32(util::trim_ascii(cols[1]), func_ea)) continue;
            AbiSummary abi;
            u32 mask = 0;
            if (util::parse_hex_u32(util::trim_ascii(cols[2]), mask)) {
                abi.reg_arg_mask = static_cast<emit::RegArgMask>(mask);
                abi.locks.reg_arg_mask = true;
            }
            std::int32_t stack_bytes = 0;
            if (util::parse_i32(util::trim_ascii(cols[3]), stack_bytes) &&
                stack_bytes >= 0) {
                abi.stack_arg_bytes = StackArgBytes::known(static_cast<u32>(stack_bytes));
                abi.locks.stack_arg_bytes = true;
            }
            std::int32_t ret_bytes = 0;
            if (util::parse_i32(util::trim_ascii(cols[4]), ret_bytes) &&
                ret_bytes >= 0 && ret_bytes <= 0xFFFF) {
                abi.ret_bytes = RetBytesLat::known(static_cast<u16>(ret_bytes));
                abi.locks.ret_bytes = true;
            }
            const std::string cleanup_s = to_lower_ascii(util::trim_ascii(cols[5]));
            if (cleanup_s == "caller") {
                abi.cleanup = CleanupLat::Caller;
                abi.locks.cleanup = true;
            } else if (cleanup_s == "callee") {
                abi.cleanup = CleanupLat::Callee;
                abi.locks.cleanup = true;
            }
            program.add_function(func_ea, abi);
        }
    }
    return true;
}

std::size_t preseed_host_overrides(
    const std::string& host_overrides_path,
    const std::string& manual_overrides_path,
    UnifiedProgram& program,
    std::set<guest_ea>* out_eh_runtime_eas,
    std::string* error) {
    if (is_file_missing(host_overrides_path)) {
        return 0;
    }
    std::string host_text;
    std::string err;
    if (!util::read_file_text(host_overrides_path, host_text, err)) {
        util::fail(error, err);
        return 0;
    }

    // 1. Parse host-overrides.tsv: HOST <ea> <reason> <note>
    std::set<guest_ea> host_eas;
    {
        std::istringstream iss(std::string(util::strip_utf8_bom(host_text)));
        std::string line;
        while (std::getline(iss, line)) {
            const std::string_view sv = util::trim_ascii(util::trim_cr(line));
            if (sv.empty() || sv.front() == '#') continue;
            const auto cols = util::split_tabs(sv);
            if (cols.size() < 3 || util::trim_ascii(cols[0]) != "HOST") continue;
            u32 ea = 0;
            if (!util::parse_hex_u32(util::trim_ascii(cols[1]), ea)) continue;
            host_eas.insert(ea);
            if (out_eh_runtime_eas != nullptr &&
                util::trim_ascii(cols[2]) == "crt_eh_runtime") {
                out_eh_runtime_eas->insert(ea);
            }
        }
    }

    if (host_eas.empty() || is_file_missing(manual_overrides_path)) {
        return 0;
    }

    std::string manual_text;
    if (!util::read_file_text(manual_overrides_path, manual_text, err)) {
        util::fail(error, err);
        return 0;
    }

    // 2. Parse manual-overrides.tsv: GROUP / MEMBER / RETEA
    std::map<std::string, AbiSummary> groups;
    std::map<guest_ea, std::string> member_group;
    std::map<guest_ea, ReturnKindLat> retea_kind;
    {
        std::istringstream iss(std::string(util::strip_utf8_bom(manual_text)));
        std::string line;
        while (std::getline(iss, line)) {
            const std::string_view sv = util::trim_ascii(util::trim_cr(line));
            if (sv.empty() || sv.front() == '#') continue;
            const auto cols = util::split_tabs(sv);
            if (cols.empty()) continue;
            const std::string_view tag = util::trim_ascii(cols[0]);
            if (tag == "GROUP" && cols.size() >= 7) {
                const std::string name(util::trim_ascii(cols[1]));
                AbiSummary abi;
                u8 mask = 0;
                if (util::trim_ascii(cols[2]) == "1") {
                    mask |= static_cast<u8>(emit::RegArgMask::Ecx);
                }
                if (util::trim_ascii(cols[3]) == "1") {
                    mask |= static_cast<u8>(emit::RegArgMask::Edx);
                }
                abi.reg_arg_mask = static_cast<emit::RegArgMask>(mask);
                abi.locks.reg_arg_mask = true;

                const std::string_view stacks = util::trim_ascii(cols[4]);
                if (stacks == "-") {
                    abi.stack_arg_bytes = StackArgBytes::known(0);
                    abi.locks.stack_arg_bytes = true;
                } else {
                    u32 max_end = 0;
                    bool any_off = false;
                    std::size_t pos = 0;
                    while (pos <= stacks.size()) {
                        const std::size_t comma = stacks.find(',', pos);
                        const std::string_view tok = util::trim_ascii(
                            comma == std::string_view::npos
                                ? stacks.substr(pos)
                                : stacks.substr(pos, comma - pos));
                        std::int32_t off = 0;
                        if (!tok.empty() && util::parse_i32(tok, off) && off >= 0) {
                            const u32 end_b = static_cast<u32>(off) + 4u;
                            if (end_b > max_end) max_end = end_b;
                            any_off = true;
                        }
                        if (comma == std::string_view::npos) break;
                        pos = comma + 1;
                    }
                    if (any_off) {
                        abi.stack_arg_bytes = StackArgBytes::known(max_end);
                        abi.locks.stack_arg_bytes = true;
                    }
                }

                const std::string cleanup_s = to_lower_ascii(util::trim_ascii(cols[5]));
                if (cleanup_s == "caller") {
                    abi.cleanup = CleanupLat::Caller;
                    abi.locks.cleanup = true;
                } else if (cleanup_s == "callee") {
                    abi.cleanup = CleanupLat::Callee;
                    abi.locks.cleanup = true;
                }

                std::int32_t ret_imm = 0;
                if (util::parse_i32(util::trim_ascii(cols[6]), ret_imm) &&
                    ret_imm >= 0 && ret_imm <= 0xFFFF &&
                    abi.cleanup != CleanupLat::Unset) {
                    abi.ret_bytes = RetBytesLat::known(static_cast<u16>(ret_imm));
                    abi.locks.ret_bytes = true;
                }

                groups[name] = abi;
            } else if (tag == "MEMBER" && cols.size() >= 3) {
                u32 ea = 0;
                if (!util::parse_hex_u32(util::trim_ascii(cols[2]), ea)) continue;
                member_group[ea] = std::string(util::trim_ascii(cols[1]));
            } else if (tag == "RETEA" && cols.size() >= 3) {
                u32 ea = 0;
                if (!util::parse_hex_u32(util::trim_ascii(cols[1]), ea)) continue;
                const std::string rk_s = to_lower_ascii(util::trim_ascii(cols[2]));
                if (rk_s == "u32") {
                    retea_kind[ea] = ReturnKindLat::U32;
                } else if (rk_s == "u64") {
                    retea_kind[ea] = ReturnKindLat::U64;
                } else if (rk_s == "double") {
                    retea_kind[ea] = ReturnKindLat::Double;
                } else if (rk_s == "void") {
                    retea_kind[ea] = ReturnKindLat::Void;
                }
            }
        }
    }

    // 3. Pre-seed locked initial_abi for host functions that have signatures.
    std::size_t seeded = 0;
    for (guest_ea ea : host_eas) {
        AbiSummary abi;
        bool has_any = false;
        if (auto mit = member_group.find(ea); mit != member_group.end()) {
            if (auto git = groups.find(mit->second); git != groups.end()) {
                abi = git->second;
                has_any = true;
            }
        }
        if (auto rit = retea_kind.find(ea); rit != retea_kind.end()) {
            abi.return_kind = rit->second;
            abi.locks.return_kind = true;
            has_any = true;
        }
        if (!has_any) continue;
        program.add_function(ea, abi);
        ++seeded;
    }
    return seeded;
}
// ---------------------------------------------------------------------------

ExtractCfg build_extract_cfg(const FunctionExtractInput& input,
                             const CodeBytesReader& reader) {
    ExtractCfg cfg;
    cfg.entry_ea = input.entry_ea;

    const auto ranges = merge_ranges(input.normal_ranges);
    if (ranges.empty()) return cfg;

    // Index switch tables by site_ea.
    std::map<guest_ea, const SwitchTableFact*> switch_by_site;
    for (const auto& sw : input.switch_tables) {
        switch_by_site[sw.site_ea] = &sw;
    }

    // Step 1: Decode all instructions in normal_ranges.
    std::map<guest_ea, DecodedInsn> decoded;
    for (const auto& r : ranges) {
        guest_ea ea = r.begin;
        while (ea < r.end) {
            const auto bytes = reader(ea);
            if (bytes.empty()) break;
            const DecodeResult dr = decode_instruction(bytes, ea);
            if (!dr.ok() || dr.insn->length == 0) {
                break;
            }
            if (ea + dr.insn->length > r.end) break;
            decoded.emplace(ea, *dr.insn);
            ea += dr.insn->length;
        }
    }
    cfg.decoded_insns = decoded.size();
    if (decoded.empty()) return cfg;

    // Step 2: Collect block leaders (entry, range starts, branch targets,
    //         fallthroughs after control transfer, switch case targets).
    std::set<guest_ea> leaders;
    if (decoded.count(input.entry_ea) != 0) {
        leaders.insert(input.entry_ea);
    }
    for (const auto& r : ranges) {
        if (decoded.count(r.begin) != 0) leaders.insert(r.begin);
    }
    for (const auto& [ea, insn] : decoded) {
        const guest_ea next_ea = ea + insn.length;
        if (auto sit = switch_by_site.find(ea); sit != switch_by_site.end()) {
            ++cfg.switch_sites_applied;
            if (decoded.count(sit->second->default_ea) != 0) {
                leaders.insert(sit->second->default_ea);
            }
            for (const auto& c : sit->second->cases) {
                if (decoded.count(c.target_ea) != 0) {
                    leaders.insert(c.target_ea);
                }
            }
            if (decoded.count(next_ea) != 0) {
                leaders.insert(next_ea);
            }
            continue;
        }
        if (insn.op == Op::Jcc || insn.op == Op::Jmp) {
            if (insn.branch == BranchKind::Direct && insn.branch_target.has_value()) {
                if (decoded.count(*insn.branch_target) != 0) {
                    leaders.insert(*insn.branch_target);
                }
            }
            if (decoded.count(next_ea) != 0) {
                leaders.insert(next_ea);
            }
        } else if (insn.op == Op::Ret || insn.flow == FlowClass::Trap ||
                   insn.flow == FlowClass::Unsupported) {
            if (decoded.count(next_ea) != 0) {
                leaders.insert(next_ea);
            }
        }
    }

    // Ensure entry_ea is block 0 if present.
    std::vector<guest_ea> ordered_leaders;
    ordered_leaders.reserve(leaders.size());
    if (leaders.count(input.entry_ea) != 0) {
        ordered_leaders.push_back(input.entry_ea);
    }
    for (guest_ea l : leaders) {
        if (l != input.entry_ea) ordered_leaders.push_back(l);
    }

    // Step 3: Materialize basic blocks.
    cfg.blocks.reserve(ordered_leaders.size());
    for (guest_ea start : ordered_leaders) {
        auto it = decoded.find(start);
        if (it == decoded.end()) continue;
        const std::size_t idx = cfg.blocks.size();
        ExtractBasicBlock bb;
        bb.index = idx;
        bb.start_ea = start;
        guest_ea cur = start;
        while (it != decoded.end() && it->first == cur) {
            if (cur != start && leaders.count(cur) != 0) break;
            const DecodedInsn& insn = it->second;
            bb.insn_eas.push_back(cur);
            cfg.ea_to_block[cur] = idx;
            const guest_ea next_ea = cur + insn.length;
            if (switch_by_site.count(cur) != 0 ||
                insn.op == Op::Jcc || insn.op == Op::Jmp ||
                insn.op == Op::Ret || insn.flow == FlowClass::Trap ||
                insn.flow == FlowClass::Unsupported) {
                cur = next_ea;
                break;
            }
            cur = next_ea;
            ++it;
        }
        bb.end_ea = cur;
        cfg.blocks.push_back(std::move(bb));
    }

    // Step 4: Connect successor/predecessor edges (including switch cases!).
    auto add_edge = [&](std::size_t from, std::size_t to) {
        auto& succs = cfg.blocks[from].succs;
        if (std::find(succs.begin(), succs.end(), to) != succs.end()) return;
        succs.push_back(to);
        cfg.blocks[to].preds.push_back(from);
        cfg.edges.push_back({from, to, false});
    };

    for (std::size_t i = 0; i < cfg.blocks.size(); ++i) {
        if (cfg.blocks[i].insn_eas.empty()) continue;
        const guest_ea last_ea = cfg.blocks[i].insn_eas.back();
        const auto& insn = decoded.at(last_ea);
        const guest_ea next_ea = last_ea + insn.length;

        if (auto sit = switch_by_site.find(last_ea); sit != switch_by_site.end()) {
            // Preserve all switch case targets as in-CFG edges.
            std::set<guest_ea> targets;
            if (sit->second->default_ea != 0) targets.insert(sit->second->default_ea);
            for (const auto& c : sit->second->cases) {
                targets.insert(c.target_ea);
            }
            for (guest_ea t : targets) {
                if (auto bit = cfg.ea_to_block.find(t); bit != cfg.ea_to_block.end()) {
                    add_edge(i, bit->second);
                }
            }
            continue;
        }

        if (insn.op == Op::Jmp) {
            if (insn.branch == BranchKind::Direct && insn.branch_target.has_value()) {
                if (auto bit = cfg.ea_to_block.find(*insn.branch_target);
                    bit != cfg.ea_to_block.end()) {
                    add_edge(i, bit->second);
                }
            }
            continue;
        }

        if (insn.op == Op::Jcc) {
            if (insn.branch == BranchKind::Direct && insn.branch_target.has_value()) {
                if (auto bit = cfg.ea_to_block.find(*insn.branch_target);
                    bit != cfg.ea_to_block.end()) {
                    add_edge(i, bit->second);
                }
            }
            if (auto bit = cfg.ea_to_block.find(next_ea); bit != cfg.ea_to_block.end()) {
                add_edge(i, bit->second);
            }
            continue;
        }

        if (insn.op == Op::Ret || insn.flow == FlowClass::Trap ||
            insn.flow == FlowClass::Unsupported) {
            continue;
        }

        if (auto bit = cfg.ea_to_block.find(next_ea); bit != cfg.ea_to_block.end()) {
            add_edge(i, bit->second);
        }
    }

    // Step 5: Mark back-edges via deterministic DFS from block 0.
    if (!cfg.blocks.empty()) {
        std::vector<u8> color(cfg.blocks.size(), 0);  // 0=white, 1=gray, 2=black
        std::vector<std::pair<std::size_t, std::size_t>> stack;
        auto mark_back = [&](std::size_t u, std::size_t v) {
            for (auto& e : cfg.edges) {
                if (e.from_block == u && e.to_block == v) {
                    e.is_backedge = true;
                }
            }
            auto& be = cfg.blocks[v].backedge_preds;
            if (std::find(be.begin(), be.end(), u) == be.end()) {
                be.push_back(u);
            }
        };
        color[0] = 1;
        stack.push_back({0, 0});
        while (!stack.empty()) {
            auto& [u, next_idx] = stack.back();
            if (next_idx >= cfg.blocks[u].succs.size()) {
                color[u] = 2;
                stack.pop_back();
                continue;
            }
            const std::size_t v = cfg.blocks[u].succs[next_idx++];
            if (color[v] == 1) {
                mark_back(u, v);
            } else if (color[v] == 0) {
                color[v] = 1;
                stack.push_back({v, 0});
            }
        }
    }

    return cfg;
}

// ---------------------------------------------------------------------------
// 4. Phase 1 single-function constraint extraction
// ---------------------------------------------------------------------------

FunctionExtractStats extract_function_into_program(
    UnifiedProgram& program,
    const FunctionExtractInput& input,
    const CodeBytesReader& reader) {
    FunctionExtractStats stats;
    const ExtractCfg cfg = build_extract_cfg(input, reader);
    stats.blocks = cfg.blocks.size();
    stats.insns = cfg.decoded_insns;
    if (cfg.blocks.empty()) return stats;

    const guest_ea func_ea = input.entry_ea;
    const std::size_t c_before = program.constraints.size();

    FunctionMeta& fmeta = program.add_function(func_ea);
    if (fmeta.ret_var == kInvalidVar) {
        fmeta.ret_var = program.new_var(format_hex(func_ea) + "_ret", func_ea);
    }
    const RegionId stack_region = RegionId::func_stack(func_ea);
    program.ensure_region(stack_region);

    std::map<guest_ea, const SwitchTableFact*> switch_by_site;
    for (const auto& sw : input.switch_tables) {
        switch_by_site[sw.site_ea] = &sw;
    }

    // Create entry GPR variables (ESP initialized to FuncStack(func_ea) + 0).
    std::array<VarId, 8> entry_regs{};
    for (u8 i = 0; i < 8; ++i) {
        const auto g = static_cast<Gpr32>(i);
        AbstractValue init_v = AbstractValue::make_bottom();
        if (g == Gpr32::Esp) {
            init_v = AbstractValue::make_ptr(stack_region, OffsetExpr::make_const(0));
        }
        const VarId v = program.new_var(
            format_hex(func_ea) + "_in_" + gpr32_name(g), func_ea, init_v);
        entry_regs[i] = v;
        fmeta.entry_regs[g] = v;
    }

    // Allocate per-block entry phi variables for blocks with predecessors.
    const std::size_t nblocks = cfg.blocks.size();
    std::vector<BlockEnvState> in_states(nblocks);
    std::vector<BlockEnvState> out_states(nblocks);
    std::vector<std::array<bool, 8>> has_phi(nblocks);
    for (auto& arr : has_phi) arr.fill(false);

    for (std::size_t b = 0; b < nblocks; ++b) {
        if (b == 0 && cfg.blocks[b].preds.empty()) {
            in_states[b].regs = entry_regs;
            in_states[b].esp_delta = 0;
            in_states[b].unmodified_entry_regs = 0x3Fu;  // all 6 GPRs
            in_states[b].assigned_regs = 0u;
            in_states[b].clobbered_regs = 0u;
        } else {
            for (u8 r = 0; r < 8; ++r) {
                const auto g = static_cast<Gpr32>(r);
                in_states[b].regs[r] = program.new_var(
                    format_hex(cfg.blocks[b].start_ea) + "_phi_" + gpr32_name(g),
                    func_ea);
                has_phi[b][r] = true;
            }
            if (b == 0) {
                in_states[b].unmodified_entry_regs = 0x3Fu;
                in_states[b].assigned_regs = 0u;
                in_states[b].clobbered_regs = 0u;
            }
        }
    }

    // Per-block outgoing branch guard facts (keyed by (from_block, to_block)).
    std::map<std::pair<std::size_t, std::size_t>, EdgeGuardFact> edge_guards;

    // Helper: create a constant var.
    auto make_const_var = [&](u32 val, const char* tag) -> VarId {
        return program.new_var(tag, func_ea, AbstractValue::make_const(val));
    };

    // Helper: resolve operand into a VarId for reading (may emit Load for Mem).
    auto read_operand = [&](const DecodedInsn& insn,
                            const Operand& op,
                            BlockEnvState& st) -> VarId {
        if (op.kind == OperandKind::Reg) {
            if (auto g = as_gpr32(op.reg); g.has_value()) {
                return st.regs[static_cast<u8>(*g)];
            }
            if (auto pg = reg_to_parent_gpr32(op.reg); pg.has_value()) {
                // Sub-register read yields Scalar (preserves zero-pollution).
                return program.new_var("subreg_r", func_ea, AbstractValue::make_scalar());
            }
            return program.new_var("reg_r", func_ea, AbstractValue::make_scalar());
        }
        if (op.kind == OperandKind::Imm) {
            const u32 val = static_cast<u32>(
                op.imm_signed ? static_cast<u64>(sign_extend_imm(op.imm, op.imm_width_bits))
                              : op.imm);
            return make_const_var(val, "imm");
        }
        if (op.kind == OperandKind::Mem) {
            const u8 w = width_bytes_from_bits(op.width_bits);
            if (is_seh_segment(insn, op.mem)) {
                ++stats.seh_exempt_loads;
                return program.new_var("seh_r", func_ea, AbstractValue::make_scalar());
            }
            const VarId dst = program.new_var("ld", func_ea);
            if (op.mem.has_base) {
                const auto bg = as_gpr32(op.mem.base);
                const VarId base_v = bg.has_value()
                                         ? st.regs[static_cast<u8>(*bg)]
                                         : program.new_var("base_unk", func_ea);
                const AccessOffset acc = compute_access_offset(op.mem, st);
                program.add_load(func_ea, insn.ea, dst, base_v, acc, w);
            } else {
                const u32 abs_base = static_cast<u32>(op.mem.has_disp ? op.mem.disp : 0);
                const VarId gbase = program.new_var(
                    "gbase", func_ea,
                    AbstractValue::make_ptr(RegionId::global_data(),
                                            OffsetExpr::make_const(abs_base)));
                AccessOffset acc = AccessOffset::make_const(0);
                if (op.mem.has_index) {
                    MemOperand rel = op.mem;
                    rel.has_disp = false;
                    rel.disp = 0;
                    acc = compute_access_offset(rel, st);
                }
                program.add_load(func_ea, insn.ea, dst, gbase, acc, w);
            }
            return dst;
        }
        return program.new_var("unk_r", func_ea, AbstractValue::make_scalar());
    };

    // Helper: emit a Store to a memory operand.
    auto write_mem = [&](const DecodedInsn& insn,
                         const MemOperand& mem,
                         u8 width_bits,
                         VarId src_v,
                         const BlockEnvState& st) {
        const u8 w = width_bytes_from_bits(width_bits);
        if (is_seh_segment(insn, mem)) {
            ++stats.seh_exempt_stores;
            return;
        }
        if (mem.has_base) {
            const auto bg = as_gpr32(mem.base);
            const VarId base_v = bg.has_value()
                                     ? st.regs[static_cast<u8>(*bg)]
                                     : program.new_var("base_unk", func_ea);
            const AccessOffset acc = compute_access_offset(mem, st);
            program.add_store(func_ea, insn.ea, base_v, acc, src_v, w);
        } else {
            const u32 abs_base = static_cast<u32>(mem.has_disp ? mem.disp : 0);
            const VarId gbase = program.new_var(
                "gbase", func_ea,
                AbstractValue::make_ptr(RegionId::global_data(),
                                        OffsetExpr::make_const(abs_base)));
            AccessOffset acc = AccessOffset::make_const(0);
            if (mem.has_index) {
                MemOperand rel = mem;
                rel.has_disp = false;
                rel.disp = 0;
                acc = compute_access_offset(rel, st);
            }
            program.add_store(func_ea, insn.ea, gbase, acc, src_v, w);
        }
    };

    // Per-block affine bitwise transfer for (unmodified_entry_regs,
    // assigned_regs, clobbered_regs) so we can run a true monotonic
    // fixed-point over the full CFG (including backedges and non-sequential
    // block numbering where a block's only predecessors have p > b).
    struct BlockRegMaskTransfer {
        u8 kill_unmod = 0;
        u8 kill_assign = 0;
        u8 set_assign = 0;
        u8 kill_clob = 0;
        u8 set_clob = 0;
    };
    struct RecordedCallMask {
        std::size_t constraint_idx = 0;
        std::size_t block_idx = 0;
        BlockRegMaskTransfer prefix{};
    };
    std::vector<BlockRegMaskTransfer> block_xfers(nblocks);
    BlockRegMaskTransfer cur_xfer{};
    std::vector<RecordedCallMask> recorded_calls;

    // Helper: allocate a fresh SSA version of a GPR32 register.
    auto fresh_reg = [&](BlockEnvState& st, Gpr32 g, guest_ea ea) -> VarId {
        const u8 idx = static_cast<u8>(g);
        const VarId nv = program.new_var(
            std::string(gpr32_name(g)) + "_" + format_hex(ea), func_ea);
        st.regs[idx] = nv;
        st.consts[idx] = std::nullopt;
        st.guards[idx].clear();
        const u8 bit = static_cast<u8>(reg_arg_bit(g));
        if (bit != 0) {
            st.unmodified_entry_regs = static_cast<u8>(st.unmodified_entry_regs & ~bit);
            st.assigned_regs |= bit;
            st.clobbered_regs = static_cast<u8>(st.clobbered_regs & ~bit);
            cur_xfer.kill_unmod |= bit;
            cur_xfer.set_assign |= bit;
            cur_xfer.kill_assign = static_cast<u8>(cur_xfer.kill_assign & ~bit);
            cur_xfer.kill_clob |= bit;
            cur_xfer.set_clob = static_cast<u8>(cur_xfer.set_clob & ~bit);
        }
        return nv;
    };

    // Step 2: Translate each block in order (propagating RangeGuard facts
    //         along immediate-dominator / single-predecessor edges).
    for (std::size_t b = 0; b < nblocks; ++b) {
        cur_xfer = BlockRegMaskTransfer{};
        BlockEnvState st = in_states[b];
        if (b > 0 && cfg.blocks[b].preds.size() == 1) {
            const std::size_t p = cfg.blocks[b].preds[0];
            if (p < b) {
                st.consts = out_states[p].consts;
                st.guards = out_states[p].guards;
                st.esp_delta = out_states[p].esp_delta;
                st.unmodified_entry_regs = out_states[p].unmodified_entry_regs;
                st.assigned_regs = out_states[p].assigned_regs;
                st.clobbered_regs = out_states[p].clobbered_regs;
                if (auto git = edge_guards.find({p, b}); git != edge_guards.end()) {
                    apply_edge_guard(st, git->second);
                }
            }
        } else if (b > 0 && !cfg.blocks[b].preds.empty()) {
            bool any_fwd = false;
            u8 unmod = 0x3Fu;
            u8 assigned = 0x3Fu;
            u8 clob = 0u;
            for (std::size_t p : cfg.blocks[b].preds) {
                if (p < b) {
                    any_fwd = true;
                    unmod = static_cast<u8>(unmod & out_states[p].unmodified_entry_regs);
                    assigned = static_cast<u8>(assigned & out_states[p].assigned_regs);
                    clob |= out_states[p].clobbered_regs;
                }
            }
            if (any_fwd) {
                st.unmodified_entry_regs = unmod;
                st.assigned_regs = assigned;
                st.clobbered_regs = clob;
            }
        }

        FlagCompareFact last_cmp;

        for (guest_ea ea : cfg.blocks[b].insn_eas) {
            const auto bytes = reader(ea);
            if (bytes.empty()) continue;
            const DecodeResult dr = decode_instruction(bytes, ea);
            if (!dr.ok()) continue;
            const DecodedInsn& insn = *dr.insn;
            const guest_ea next_ea = ea + insn.length;

            // --- Switch table jmp (in-CFG, never a Call) ---
            if (switch_by_site.count(ea) != 0) {
                stats.switch_edges += cfg.blocks[b].succs.size();
                continue;
            }

            // --- String instructions ---
            if (insn.op == Op::Stosd) {
                ++stats.string_stosd;
                const auto ecx_c = st.consts[static_cast<u8>(Gpr32::Ecx)];
                AccessOffset acc = AccessOffset::make_strided_range(0, 4, false, 0);
                if (ecx_c.has_value() && *ecx_c > 0) {
                    const std::int64_t bound =
                        static_cast<std::int64_t>(*ecx_c - 1) * 4;
                    acc = AccessOffset::make_strided_range(0, 4, true, bound);
                }
                program.add_store(func_ea, ea,
                                  st.regs[static_cast<u8>(Gpr32::Edi)],
                                  acc,
                                  st.regs[static_cast<u8>(Gpr32::Eax)],
                                  4);
                fresh_reg(st, Gpr32::Edi, ea);
                if (insn.rep != 0) {
                    fresh_reg(st, Gpr32::Ecx, ea);
                }
                continue;
            }

            if (is_string_movsd(insn)) {
                ++stats.string_movsd;
                const auto ecx_c = st.consts[static_cast<u8>(Gpr32::Ecx)];
                AccessOffset acc = AccessOffset::make_strided_range(0, 4, false, 0);
                if (ecx_c.has_value() && *ecx_c > 0) {
                    const std::int64_t bound =
                        static_cast<std::int64_t>(*ecx_c - 1) * 4;
                    acc = AccessOffset::make_strided_range(0, 4, true, bound);
                }
                const VarId tmp = program.new_var("movsd_tmp", func_ea);
                program.add_load(func_ea, ea, tmp,
                                 st.regs[static_cast<u8>(Gpr32::Esi)], acc, 4);
                program.add_store(func_ea, ea,
                                  st.regs[static_cast<u8>(Gpr32::Edi)], acc, tmp, 4);
                fresh_reg(st, Gpr32::Esi, ea);
                fresh_reg(st, Gpr32::Edi, ea);
                if (insn.rep != 0) {
                    fresh_reg(st, Gpr32::Ecx, ea);
                }
                continue;
            }

            // --- xchg (two directed Flow edges via temp) ---
            if (insn.mnemonic == "xchg" && insn.operand_count >= 2) {
                const auto g0 = (insn.operands[0].kind == OperandKind::Reg)
                                    ? as_gpr32(insn.operands[0].reg)
                                    : std::nullopt;
                const auto g1 = (insn.operands[1].kind == OperandKind::Reg)
                                    ? as_gpr32(insn.operands[1].reg)
                                    : std::nullopt;
                if (g0.has_value() && g1.has_value()) {
                    const VarId old0 = st.regs[static_cast<u8>(*g0)];
                    const VarId old1 = st.regs[static_cast<u8>(*g1)];
                    const VarId tmp = program.new_var("xchg_tmp", func_ea);
                    const VarId new0 = fresh_reg(st, *g0, ea);
                    const VarId new1 = fresh_reg(st, *g1, ea);
                    program.add_flow(func_ea, ea, tmp, old0);
                    program.add_flow(func_ea, ea, new0, old1);
                    program.add_flow(func_ea, ea, new1, tmp);
                    continue;
                }
            }

            // --- push x: Offset(esp', esp, -4) + Store(esp', 0, x, 4) ---
            if (insn.op == Op::Push && insn.operand_count >= 1) {
                const VarId src_v = read_operand(insn, insn.operands[0], st);
                const VarId old_esp = st.regs[static_cast<u8>(Gpr32::Esp)];
                const VarId new_esp = fresh_reg(st, Gpr32::Esp, ea);
                program.add_offset(func_ea, ea, new_esp, old_esp,
                                   OffsetExpr::make_const(-4));
                program.add_store(func_ea, ea, new_esp,
                                  AccessOffset::make_const(0), src_v, 4);
                if (st.esp_delta.has_value()) *st.esp_delta -= 4;
                continue;
            }

            // --- pop x: Load(x, esp, 0, 4) + Offset(esp', esp, +4) ---
            if (insn.op == Op::Pop && insn.operand_count >= 1) {
                const VarId old_esp = st.regs[static_cast<u8>(Gpr32::Esp)];
                const VarId loaded = program.new_var("pop_v", func_ea);
                program.add_load(func_ea, ea, loaded, old_esp,
                                 AccessOffset::make_const(0), 4);
                if (insn.operands[0].kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                        const VarId nv = fresh_reg(st, *g, ea);
                        program.add_flow(func_ea, ea, nv, loaded);
                    }
                } else if (insn.operands[0].kind == OperandKind::Mem) {
                    write_mem(insn, insn.operands[0].mem,
                              insn.operands[0].width_bits, loaded, st);
                }
                const VarId new_esp = fresh_reg(st, Gpr32::Esp, ea);
                program.add_offset(func_ea, ea, new_esp, old_esp,
                                   OffsetExpr::make_const(4));
                if (st.esp_delta.has_value()) *st.esp_delta += 4;
                continue;
            }

            // --- lea dst, [base + idx*scale + disp] (unconditional Offset) ---
            if (insn.op == Op::Lea && insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Mem) {
                const auto dg = as_gpr32(insn.operands[0].reg);
                if (dg.has_value()) {
                    const MemOperand& m = insn.operands[1].mem;
                    const std::int64_t disp = m.has_disp ? m.disp : 0;
                    const VarId old_base = (m.has_base && as_gpr32(m.base).has_value())
                                               ? st.regs[static_cast<u8>(*as_gpr32(m.base))]
                                               : kInvalidVar;
                    const VarId old_idx = (m.has_index && as_gpr32(m.index).has_value())
                                              ? st.regs[static_cast<u8>(*as_gpr32(m.index))]
                                              : kInvalidVar;
                    const VarId dst = fresh_reg(st, *dg, ea);
                    if (old_base != kInvalidVar && old_idx != kInvalidVar && m.scale == 1) {
                        program.add_offset_dual(func_ea, ea, dst, old_base, old_idx, disp);
                    } else if (old_base != kInvalidVar && old_idx == kInvalidVar) {
                        program.add_offset(func_ea, ea, dst, old_base,
                                           OffsetExpr::make_const(disp));
                    } else if (old_base != kInvalidVar && old_idx != kInvalidVar) {
                        const OffsetExpr off = (m.scale >= 2)
                                                   ? OffsetExpr::make_congruent(disp, m.scale)
                                                   : OffsetExpr::make_any();
                        program.add_offset(func_ea, ea, dst, old_base, off);
                    } else if (old_base == kInvalidVar && old_idx == kInvalidVar) {
                        const VarId c = make_const_var(static_cast<u32>(disp), "lea_c");
                        program.add_flow(func_ea, ea, dst, c);
                        st.consts[static_cast<u8>(*dg)] = static_cast<u32>(disp);
                    } else {
                        const VarId sc = program.new_var("lea_idx", func_ea,
                                                         AbstractValue::make_scalar());
                        program.add_flow(func_ea, ea, dst, sc);
                    }
                    continue;
                }
            }

            // --- mov / movzx / movsx ---
            if ((insn.op == Op::Mov || insn.op == Op::Movzx || insn.op == Op::Movsx) &&
                insn.operand_count >= 2) {
                const Operand& op0 = insn.operands[0];
                const Operand& op1 = insn.operands[1];
                // Skip SSE2/FP moves cleanly (do not treat as string ops).
                if (insn.fp_or_vector) {
                    continue;
                }
                if (op0.kind == OperandKind::Reg) {
                    if (auto dg = as_gpr32(op0.reg); dg.has_value()) {
                        const u8 d_idx = static_cast<u8>(*dg);
                        if (insn.op == Op::Movzx) {
                            const VarId src_v = read_operand(insn, op1, st);
                            const VarId dst = fresh_reg(st, *dg, ea);
                            program.add_flow(func_ea, ea, dst, src_v);
                            st.guards[d_idx].nonneg = true;
                            st.guards[d_idx].has_upper = false;
                            continue;
                        }
                        if (insn.op == Op::Movsx) {
                            const VarId src_v = read_operand(insn, op1, st);
                            const VarId dst = fresh_reg(st, *dg, ea);
                            program.add_flow(func_ea, ea, dst, src_v);
                            continue;
                        }
                        // Plain mov r32, ...
                        std::optional<u32> new_const;
                        RangeGuard new_guard;
                        if (op1.kind == OperandKind::Imm) {
                            new_const = static_cast<u32>(
                                op1.imm_signed
                                    ? static_cast<u64>(sign_extend_imm(op1.imm, op1.imm_width_bits))
                                    : op1.imm);
                        } else if (op1.kind == OperandKind::Reg) {
                            if (auto sg = as_gpr32(op1.reg); sg.has_value()) {
                                const u8 s_idx = static_cast<u8>(*sg);
                                new_const = st.consts[s_idx];
                                new_guard = st.guards[s_idx];
                            }
                        }
                        const VarId src_v = read_operand(insn, op1, st);
                        const VarId dst = fresh_reg(st, *dg, ea);
                        program.add_flow(func_ea, ea, dst, src_v);
                        st.consts[d_idx] = new_const;
                        st.guards[d_idx] = new_guard;
                        continue;
                    }
                } else if (op0.kind == OperandKind::Mem) {
                    const VarId src_v = read_operand(insn, op1, st);
                    write_mem(insn, op0.mem, op0.width_bits, src_v, st);
                    continue;
                }
            }

            // --- test / cmp (record local range guard facts) ---
            if (insn.op == Op::Test && insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Reg &&
                insn.operands[0].reg == insn.operands[1].reg) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    last_cmp = {FlagCompareFact::Kind::TestSelf,
                                static_cast<u8>(*g), 0};
                }
                continue;
            }
            if (insn.op == Op::Cmp && insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Imm) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    const u32 imm = static_cast<u32>(
                        insn.operands[1].imm_signed
                            ? static_cast<u64>(sign_extend_imm(
                                  insn.operands[1].imm, insn.operands[1].imm_width_bits))
                            : insn.operands[1].imm);
                    last_cmp = {FlagCompareFact::Kind::CmpImm,
                                static_cast<u8>(*g), imm};
                }
                continue;
            }

            // --- Conditional branch: attach EdgeGuardFacts to taken / fallthrough ---
            if (insn.op == Op::Jcc && last_cmp.kind != FlagCompareFact::Kind::None) {
                std::optional<std::size_t> taken_bb;
                std::optional<std::size_t> fall_bb;
                if (insn.branch == BranchKind::Direct && insn.branch_target.has_value()) {
                    if (auto bit = cfg.ea_to_block.find(*insn.branch_target);
                        bit != cfg.ea_to_block.end()) {
                        taken_bb = bit->second;
                    }
                }
                if (auto bit = cfg.ea_to_block.find(next_ea);
                    bit != cfg.ea_to_block.end()) {
                    fall_bb = bit->second;
                }
                if (last_cmp.kind == FlagCompareFact::Kind::TestSelf) {
                    if (insn.cond == Cond::S && fall_bb.has_value()) {
                        edge_guards[{b, *fall_bb}] = {true, last_cmp.gpr, true, false, 0};
                    } else if (insn.cond == Cond::Ns && taken_bb.has_value()) {
                        edge_guards[{b, *taken_bb}] = {true, last_cmp.gpr, true, false, 0};
                    }
                } else if (last_cmp.kind == FlagCompareFact::Kind::CmpImm) {
                    const u32 n = last_cmp.imm;
                    if ((insn.cond == Cond::Ae || insn.cond == Cond::Ge) &&
                        fall_bb.has_value() && n > 0) {
                        const bool set_nonneg = (insn.cond == Cond::Ae) ||
                                                st.guards[last_cmp.gpr].nonneg;
                        edge_guards[{b, *fall_bb}] = {
                            true, last_cmp.gpr, set_nonneg, true, static_cast<u64>(n - 1)};
                    } else if ((insn.cond == Cond::A || insn.cond == Cond::G) &&
                               fall_bb.has_value()) {
                        const bool set_nonneg = (insn.cond == Cond::A) ||
                                                st.guards[last_cmp.gpr].nonneg;
                        edge_guards[{b, *fall_bb}] = {
                            true, last_cmp.gpr, set_nonneg, true, static_cast<u64>(n)};
                    } else if ((insn.cond == Cond::B || insn.cond == Cond::L) &&
                               taken_bb.has_value() && n > 0) {
                        const bool set_nonneg = (insn.cond == Cond::B) ||
                                                st.guards[last_cmp.gpr].nonneg;
                        edge_guards[{b, *taken_bb}] = {
                            true, last_cmp.gpr, set_nonneg, true, static_cast<u64>(n - 1)};
                    } else if ((insn.cond == Cond::Be || insn.cond == Cond::Le) &&
                               taken_bb.has_value()) {
                        const bool set_nonneg = (insn.cond == Cond::Be) ||
                                                st.guards[last_cmp.gpr].nonneg;
                        edge_guards[{b, *taken_bb}] = {
                            true, last_cmp.gpr, set_nonneg, true, static_cast<u64>(n)};
                    }
                }
                continue;
            }

            // --- add/sub reg, imm (unconditional Offset) ---
            if ((insn.op == Op::Add || insn.op == Op::Sub) &&
                insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Imm) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    const u8 idx = static_cast<u8>(*g);
                    const std::int64_t imm = sign_extend_imm(
                        insn.operands[1].imm, insn.operands[1].imm_width_bits);
                    const std::int64_t delta = (insn.op == Op::Add) ? imm : -imm;
                    const auto prev_const = st.consts[idx];
                    const VarId old_v = st.regs[idx];
                    const VarId new_v = fresh_reg(st, *g, ea);
                    program.add_offset(func_ea, ea, new_v, old_v,
                                       OffsetExpr::make_const(delta));
                    if (prev_const.has_value()) {
                        st.consts[idx] = static_cast<u32>(
                            add_i64_wrap(static_cast<std::int64_t>(*prev_const), delta));
                    }
                    if (*g == Gpr32::Esp && st.esp_delta.has_value()) {
                        *st.esp_delta += delta;
                    }
                    last_cmp.kind = FlagCompareFact::Kind::None;
                    continue;
                }
            }

            // --- xor reg, reg (self-zero idiom) ---
            if (insn.op == Op::Xor && insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Reg &&
                insn.operands[0].reg == insn.operands[1].reg) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    const u8 idx = static_cast<u8>(*g);
                    const VarId nv = fresh_reg(st, *g, ea);
                    const VarId zero = make_const_var(0u, "zero");
                    program.add_flow(func_ea, ea, nv, zero);
                    st.consts[idx] = 0u;
                    st.guards[idx] = {true, true, 0u};
                    last_cmp.kind = FlagCompareFact::Kind::None;
                    continue;
                }
            }

            // --- and reg, imm (range guard!) ---
            if (insn.op == Op::And && insn.operand_count >= 2 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[1].kind == OperandKind::Imm) {
                if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                    const u8 idx = static_cast<u8>(*g);
                    const u32 mask = static_cast<u32>(
                        insn.operands[1].imm_signed
                            ? static_cast<u64>(sign_extend_imm(
                                  insn.operands[1].imm, insn.operands[1].imm_width_bits))
                            : insn.operands[1].imm);
                    const VarId old_v = st.regs[idx];
                    const VarId mask_v = make_const_var(mask, "and_mask");
                    const VarId nv = fresh_reg(st, *g, ea);
                    program.add_arith(func_ea, ea, nv, old_v, mask_v, ArithOp::And);
                    st.guards[idx].nonneg = true;
                    st.guards[idx].has_upper = true;
                    st.guards[idx].upper_inclusive = mask;
                    last_cmp.kind = FlagCompareFact::Kind::None;
                    continue;
                }
            }

            // --- General arithmetic ops ---
            if (const auto aop = op_to_arith_op(insn.op); aop.has_value()) {
                if (insn.operand_count >= 2 &&
                    insn.operands[0].kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                        const VarId lhs = st.regs[static_cast<u8>(*g)];
                        const VarId rhs = read_operand(insn, insn.operands[1], st);
                        const VarId nv = fresh_reg(st, *g, ea);
                        program.add_arith(func_ea, ea, nv, lhs, rhs, *aop);
                        last_cmp.kind = FlagCompareFact::Kind::None;
                        continue;
                    }
                } else if (insn.operand_count == 1 &&
                           insn.operands[0].kind == OperandKind::Reg) {
                    if (auto g = as_gpr32(insn.operands[0].reg); g.has_value()) {
                        const VarId lhs = st.regs[static_cast<u8>(*g)];
                        const VarId rhs = make_const_var(1u, "one");
                        const VarId nv = fresh_reg(st, *g, ea);
                        program.add_arith(func_ea, ea, nv, lhs, rhs, *aop);
                        last_cmp.kind = FlagCompareFact::Kind::None;
                        continue;
                    }
                }
                last_cmp.kind = FlagCompareFact::Kind::None;
                continue;
            }

            // --- ret: directed flow fmeta.ret_var <- eax ---
            if (insn.op == Op::Ret) {
                program.add_flow(func_ea, ea, fmeta.ret_var,
                                 st.regs[static_cast<u8>(Gpr32::Eax)]);
                last_cmp.kind = FlagCompareFact::Kind::None;
                continue;
            }

            // --- call / cross-procedure tail jmp ---
            const bool is_direct_in_cfg_jmp =
                (insn.op == Op::Jmp && insn.branch == BranchKind::Direct &&
                 insn.branch_target.has_value() &&
                 cfg.ea_to_block.count(*insn.branch_target) != 0);
            if (insn.op == Op::Call || (insn.op == Op::Jmp && !is_direct_in_cfg_jmp)) {
                const bool is_tail = (insn.op == Op::Jmp);
                VarId target_v = kInvalidVar;
                std::string target_kind = "unknown";

                if (insn.branch == BranchKind::Direct && insn.branch_target.has_value()) {
                    const guest_ea tgt = *insn.branch_target;
                    target_kind = "direct";
                    const bool known = input.known_entries
                                           ? (input.known_entries->count(tgt) != 0)
                                           : true;
                    target_v = program.new_var(
                        "call_tgt_" + format_hex(tgt),
                        func_ea,
                        known ? AbstractValue::make_fn_ptr({tgt})
                              : AbstractValue::make_const(tgt));
                } else if (insn.operand_count >= 1) {
                    const Operand& op0 = insn.operands[0];
                    if (op0.kind == OperandKind::Reg) {
                        target_kind = "reg";
                        target_v = read_operand(insn, op0, st);
                    } else if (op0.kind == OperandKind::Mem) {
                        target_kind = op0.mem.has_base ? "mem" : "abs";
                        target_v = read_operand(insn, op0, st);
                    }
                }

                if (target_v != kInvalidVar) {
                    // v2.2: bind ALL 6 GPRs (eax/ecx/edx/ebx/esi/edi) in Call.arg_map.
                    constexpr std::array<Gpr32, 6> kArgGprs = {
                        Gpr32::Eax, Gpr32::Ecx, Gpr32::Edx,
                        Gpr32::Ebx, Gpr32::Esi, Gpr32::Edi,
                    };
                    std::vector<ArgBinding> args;
                    args.reserve(kArgGprs.size());
                    for (Gpr32 g : kArgGprs) {
                        args.push_back({g, std::nullopt,
                                        st.regs[static_cast<u8>(g)]});
                    }
                    const BlockRegMaskTransfer call_prefix = cur_xfer;
                    const u8 call_pt_mask = st.unmodified_entry_regs;
                    const u8 call_live_mask = st.assigned_regs;
                    const u8 call_clob_mask = st.clobbered_regs;
                    const VarId old_esp = st.regs[static_cast<u8>(Gpr32::Esp)];
                    const VarId ret_v = is_tail ? kInvalidVar
                                                : fresh_reg(st, Gpr32::Eax, ea);
                    VarId new_esp = kInvalidVar;
                    if (!is_tail) {
                        fresh_reg(st, Gpr32::Ecx, ea);
                        fresh_reg(st, Gpr32::Edx, ea);
                        // Phase 2 unlock: allocate a fresh SSA VarId for post-call
                        // ESP so stdcall/thiscall stack cleanup cannot reuse the
                        // pre-call ESP slot offset.
                        new_esp = fresh_reg(st, Gpr32::Esp, ea);
                        st.esp_delta = std::nullopt;
                        constexpr u8 kCallerSavedMask =
                            static_cast<u8>(emit::RegArgMask::Eax |
                                            emit::RegArgMask::Ecx |
                                            emit::RegArgMask::Edx);
                        st.assigned_regs =
                            static_cast<u8>(st.assigned_regs & ~kCallerSavedMask);
                        st.clobbered_regs |= kCallerSavedMask;
                        cur_xfer.kill_unmod |= kCallerSavedMask;
                        cur_xfer.kill_assign |= kCallerSavedMask;
                        cur_xfer.set_assign =
                            static_cast<u8>(cur_xfer.set_assign & ~kCallerSavedMask);
                        cur_xfer.set_clob |= kCallerSavedMask;
                        cur_xfer.kill_clob =
                            static_cast<u8>(cur_xfer.kill_clob & ~kCallerSavedMask);
                    }
                    const std::size_t call_idx = program.constraints.size();
                    program.add_call(
                        func_ea, ea, target_v, std::move(args), ret_v, is_tail,
                        std::move(target_kind),
                        static_cast<emit::RegArgMask>(call_live_mask),
                        call_pt_mask, call_clob_mask);
                    if (!is_tail && new_esp != kInvalidVar && old_esp != kInvalidVar) {
                        program.add_offset(func_ea, ea, new_esp, old_esp,
                                           OffsetExpr::make_any());
                    }
                    recorded_calls.push_back({call_idx, b, call_prefix});
                }
                last_cmp.kind = FlagCompareFact::Kind::None;
                continue;
            }
        }

        block_xfers[b] = cur_xfer;
        out_states[b] = st;
    }

    // Step 2b: Monotonic fixed-point over block-entry register-flow masks
    //          (unmodified_entry_regs, assigned_regs, clobbered_regs).
    //          Unvisited predecessors / backedges are skipped until reached;
    //          truly unreachable blocks stay at 0.
    if (nblocks > 0 && !recorded_calls.empty()) {
        std::vector<bool> rm_vis(nblocks, false);
        std::vector<u8> in_unmod(nblocks, 0u);
        std::vector<u8> in_assign(nblocks, 0u);
        std::vector<u8> in_clob(nblocks, 0u);
        std::vector<std::size_t> rm_q;
        std::vector<bool> rm_inq(nblocks, false);

        rm_vis[0] = true;
        in_unmod[0] = 0x3Fu;
        in_assign[0] = 0u;
        in_clob[0] = 0u;
        rm_q.push_back(0);
        rm_inq[0] = true;

        std::size_t rm_iter = 0;
        const std::size_t rm_max = nblocks * 16 + 64;
        while (!rm_q.empty() && rm_iter < rm_max) {
            ++rm_iter;
            const std::size_t b = rm_q.front();
            rm_q.erase(rm_q.begin());
            rm_inq[b] = false;

            const auto& xf = block_xfers[b];
            const u8 out_u = static_cast<u8>(in_unmod[b] & ~xf.kill_unmod);
            const u8 out_a = static_cast<u8>(
                (in_assign[b] & ~xf.kill_assign) | xf.set_assign);
            const u8 out_c = static_cast<u8>(
                (in_clob[b] & ~xf.kill_clob) | xf.set_clob);

            for (std::size_t s : cfg.blocks[b].succs) {
                if (s >= nblocks) continue;
                bool ch = false;
                if (!rm_vis[s]) {
                    rm_vis[s] = true;
                    in_unmod[s] = out_u;
                    in_assign[s] = out_a;
                    in_clob[s] = out_c;
                    ch = true;
                } else {
                    const u8 nu = static_cast<u8>(in_unmod[s] & out_u);
                    const u8 na = static_cast<u8>(in_assign[s] & out_a);
                    const u8 nc = static_cast<u8>(in_clob[s] | out_c);
                    if (nu != in_unmod[s] || na != in_assign[s] ||
                        nc != in_clob[s]) {
                        in_unmod[s] = nu;
                        in_assign[s] = na;
                        in_clob[s] = nc;
                        ch = true;
                    }
                }
                if (ch && !rm_inq[s]) {
                    rm_inq[s] = true;
                    rm_q.push_back(s);
                }
            }
        }

        for (const auto& rc : recorded_calls) {
            if (rc.constraint_idx >= program.constraints.size()) continue;
            auto& c = program.constraints[rc.constraint_idx];
            if (c.kind != ConstraintKind::Call) continue;
            const std::size_t b = rc.block_idx;
            const auto& xf = rc.prefix;
            const u8 u = static_cast<u8>(in_unmod[b] & ~xf.kill_unmod);
            const u8 a = static_cast<u8>(
                (in_assign[b] & ~xf.kill_assign) | xf.set_assign);
            const u8 cl = static_cast<u8>(
                (in_clob[b] & ~xf.kill_clob) | xf.set_clob);
            c.passthrough_reg_mask = u;
            c.caller_live_regs = static_cast<emit::RegArgMask>(a);
            c.clobbered_reg_mask = cl;
        }
    }

    // Step 3: Wire CFG block-entry phi nodes as directed Flow(phi_dst, incoming_i).
    for (const auto& edge : cfg.edges) {
        const std::size_t u = edge.from_block;
        const std::size_t v = edge.to_block;
        if (u >= nblocks || v >= nblocks) continue;
        for (u8 r = 0; r < 8; ++r) {
            if (!has_phi[v][r]) continue;
            program.add_flow(func_ea, cfg.blocks[u].end_ea,
                             in_states[v].regs[r], out_states[u].regs[r],
                             edge.is_backedge);
        }
    }

    // Phase 1 initial AbiSummary extraction (never overwrites locked fields).
    const AbiSummary initial_abi =
        extract_initial_abi(cfg, reader, switch_by_site, input.eh_runtime_eas);
    merge_unlocked_abi(fmeta.initial_abi, initial_abi);

    stats.constraints_added = program.constraints.size() - c_before;
    return stats;
}

FunctionExtractStats extract_function_from_bytes(
    UnifiedProgram& program,
    guest_ea entry_ea,
    std::span<const u8> bytes,
    guest_ea base_ea,
    const std::vector<SwitchTableFact>& switch_tables,
    const std::vector<ExtractRange>& extra_ranges,
    const std::set<guest_ea>* known_entries) {
    FunctionExtractInput input;
    input.entry_ea = entry_ea;
    input.normal_ranges.push_back(
        {base_ea, base_ea + static_cast<guest_ea>(bytes.size())});
    for (const auto& r : extra_ranges) {
        input.normal_ranges.push_back(r);
    }
    input.switch_tables = switch_tables;
    input.known_entries = known_entries;

    CodeBytesReader reader = [bytes, base_ea](guest_ea ea) -> std::span<const u8> {
        if (ea < base_ea) return {};
        const std::size_t off = static_cast<std::size_t>(ea - base_ea);
        if (off >= bytes.size()) return {};
        return bytes.subspan(off);
    };
    return extract_function_into_program(program, input, reader);
}

FunctionExtractStats extract_function_from_pe(
    UnifiedProgram& program,
    const loader::PeImage& image,
    guest_ea entry_ea,
    const std::vector<guest_ea>& other_entries,
    const GroupRangesMap* group_ranges,
    const std::set<guest_ea>* known_entries,
    ExtractCfg* out_cfg,
    const std::set<guest_ea>* eh_runtime_eas) {
    FunctionExtent extent;
    FunctionExtentInputs fin;
    fin.other_function_entries = other_entries;
    std::string err;

    FunctionExtractInput input;
    input.entry_ea = entry_ea;
    input.known_entries = known_entries;
    input.eh_runtime_eas = eh_runtime_eas;

    if (recover_function_extent(image, 0, entry_ea, fin, &extent, &err)) {
        for (const auto& r : extent.normal_ranges) {
            input.normal_ranges.push_back({r.begin, r.end});
        }
        input.switch_tables = extent.switch_tables;
    }

    if (group_ranges != nullptr) {
        if (auto it = group_ranges->find(entry_ea); it != group_ranges->end()) {
            for (const auto& gr : it->second) {
                input.normal_ranges.push_back({gr.begin, gr.end});
            }
        }
    }

    CodeBytesReader reader = [&image](guest_ea ea) -> std::span<const u8> {
        return pe_bytes_at(image, ea);
    };

    if (out_cfg != nullptr) {
        *out_cfg = build_extract_cfg(input, reader);
    }
    return extract_function_into_program(program, input, reader);
}

bool extract_program_from_pe(const loader::PeImage& image,
                             const ExtractProgramOptions& opts,
                             UnifiedProgram& program,
                             ExtractProgramSummary* out_summary,
                             std::string* error) {
    ExtractProgramSummary summary;
    const std::filesystem::path abi_dir(opts.abi_dir);

    std::vector<guest_ea> entries;
    const auto entries_path = abi_dir / "entries-v2.tsv";
    if (!load_entries_v2_tsv(entries_path.string(), entries, error)) {
        return false;
    }
    summary.functions_loaded = entries.size();
    summary.code_entries.insert(entries.begin(), entries.end());

    GroupRangesMap group_ranges;
    const auto gr_path = abi_dir / "group-ranges.tsv";
    if (!is_file_missing(gr_path.string())) {
        if (!load_group_ranges_tsv(gr_path.string(), image, group_ranges, error)) {
            return false;
        }
    }

    std::map<guest_ea, ImportContract> contracts;
    const auto ic_path = abi_dir / "import-contracts.tsv";
    if (!is_file_missing(ic_path.string())) {
        if (!load_import_contracts_tsv(ic_path.string(), contracts, error)) {
            return false;
        }
    }

    // IAT pre-seed before any PE byte injection.
    summary.iat_slots_preseeded = preseed_iat_imports(program, image, contracts);

    // v2.2: Pre-seed locked host-overrides.tsv signatures from manual-overrides.tsv.
    std::set<guest_ea> eh_runtime_eas;
    const auto host_path = abi_dir / "host-overrides.tsv";
    const auto manual_path = abi_dir / "manual-overrides.tsv";
    preseed_host_overrides(host_path.string(), manual_path.string(), program,
                           &eh_runtime_eas, error);

    // Optional manual overrides (silently skipped if absent).
    const auto ov_path = abi_dir / "dataflow-overrides.tsv";
    if (!load_optional_dataflow_overrides(ov_path.string(), program, error)) {
        return false;
    }

    const std::size_t limit =
        (opts.max_funcs > 0 && opts.max_funcs < entries.size())
            ? opts.max_funcs
            : entries.size();

    for (std::size_t i = 0; i < limit; ++i) {
        const guest_ea ea = entries[i];
        const FunctionExtractStats fs = extract_function_from_pe(
            program, image, ea, entries, &group_ranges, &summary.code_entries,
            nullptr, &eh_runtime_eas);
        ++summary.functions_extracted;
        summary.total_blocks += fs.blocks;
        summary.total_insns += fs.insns;
        summary.total_constraints += fs.constraints_added;
        summary.total_switch_edges += fs.switch_edges;
    }

    if (out_summary != nullptr) {
        *out_summary = std::move(summary);
    }
    return true;
}

}  // namespace age::engine::dataflow::unified
