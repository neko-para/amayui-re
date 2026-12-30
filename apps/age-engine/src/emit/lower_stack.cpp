#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

void Lowerer::analyze_esp_slot_addrs() {
    esp_slot_allocs_.clear();
    esp_slot_by_sub_.clear();
    esp_slot_by_mov_.clear();
    dyn_esp_read_insns_.clear();
    if (uses_dyn_alloca_16_) {
        struct DynState {
            // 0 = unvisited, 1 = active (esp = dyn_esp + delta), 2 = inactive/unknown
            int kind = 0;
            std::int64_t delta = 0;
        };
        const auto same_dyn = [](DynState a, DynState b) {
            return a.kind == b.kind && (a.kind != 1 || a.delta == b.delta);
        };
        const auto meet_dyn = [](DynState a, DynState b) -> DynState {
            if (a.kind == 0) return b;
            if (b.kind == 0) return a;
            if (a.kind == 2 || b.kind == 2) return DynState{2, 0};
            if (a.delta == b.delta) return a;
            return DynState{2, 0};
        };
        const auto dyn_stack_bytes = [](const DecodedInsn& insn,
                                        std::int64_t* bytes) -> bool {
            if (insn.stack_width_bits != 0 && insn.stack_width_bits != 32) {
                return false;
            }
            if (insn.operand_width_bits != 32 || insn.operand_count != 1) {
                return false;
            }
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
        const auto simulate_dyn_block = [&](std::size_t b, DynState in_state,
                                            bool record_reads) -> DynState {
            DynState state = in_state;
            for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
                const DecodedInsn& insn = insns_[i];
                if (insn.op == Op::Call && insn.branch == BranchKind::Direct &&
                    insn.branch_target &&
                    *insn.branch_target == kAllocaProbe16Ea) {
                    state = DynState{1, 0};
                    continue;
                }
                if (state.kind != 1) continue;
                if (insn.op == Op::Mov && insn.operand_count == 2 &&
                    insn.operands[1].kind == OperandKind::Reg &&
                    insn.operands[1].reg.cls == RegClass::Gpr32 &&
                    insn.operands[1].reg.index == 4) {
                    const Operand& dst = insn.operands[0];
                    if (dst.kind == OperandKind::Reg &&
                        dst.reg.cls == RegClass::Gpr32 &&
                        dst.reg.index != 4) {
                        if (record_reads) dyn_esp_read_insns_[i] = state.delta;
                        continue;
                    }
                    if (dst.kind == OperandKind::Mem && dst.mem.has_base &&
                        dst.mem.base.cls == RegClass::Gpr32 &&
                        dst.mem.base.index == 5 && !dst.mem.has_index &&
                        dst.mem.disp < 0 && dst.width_bits == 32) {
                        if (record_reads) dyn_esp_read_insns_[i] = state.delta;
                        continue;
                    }
                }
                if (insn.op == Op::Push) {
                    std::int64_t bytes = 0;
                    if (!dyn_stack_bytes(insn, &bytes)) {
                        state = DynState{2, 0};
                    } else {
                        state.delta -= bytes;
                    }
                    continue;
                }
                if (insn.op == Op::Pop) {
                    bool writes_esp_op =
                        insn.operand_count == 1 &&
                        insn.operands[0].kind == OperandKind::Reg &&
                        (insn.operands[0].reg.cls == RegClass::Gpr32 ||
                         insn.operands[0].reg.cls == RegClass::Gpr16) &&
                        insn.operands[0].reg.index == 4;
                    bool mem_uses_esp =
                        insn.operand_count == 1 &&
                        insn.operands[0].kind == OperandKind::Mem &&
                        ((insn.operands[0].mem.has_base &&
                          insn.operands[0].mem.base.cls == RegClass::Gpr32 &&
                          insn.operands[0].mem.base.index == 4) ||
                         (insn.operands[0].mem.has_index &&
                          insn.operands[0].mem.index.cls == RegClass::Gpr32 &&
                          insn.operands[0].mem.index.index == 4));
                    std::int64_t bytes = 0;
                    if (writes_esp_op || mem_uses_esp ||
                        !dyn_stack_bytes(insn, &bytes)) {
                        state = DynState{2, 0};
                    } else {
                        state.delta += bytes;
                    }
                    continue;
                }
                if (insn.op == Op::Call) {
                    bool known = false;
                    const u32 words = callee_stack_effect(i, &known);
                    if (!known) {
                        state = DynState{2, 0};
                    } else {
                        state.delta += static_cast<std::int64_t>(words) * 4;
                    }
                    continue;
                }
                if (is_sub_add_esp_imm(insn)) {
                    state.delta -= esp_imm_delta(insn);
                    continue;
                }
                bool writes_esp = false;
                for (u8 k = 0; k < insn.operand_count; ++k) {
                    if (insn.operands[k].kind == OperandKind::Reg &&
                        insn.operands[k].write &&
                        (insn.operands[k].reg.cls == RegClass::Gpr32 ||
                         insn.operands[k].reg.cls == RegClass::Gpr16) &&
                        insn.operands[k].reg.index == 4) {
                        writes_esp = true;
                        break;
                    }
                }
                if (writes_esp || insn.op == Op::Leave || insn.op == Op::Ret ||
                    is_unmodeled_stack_effect(insn)) {
                    state = DynState{2, 0};
                }
            }
            return state;
        };
        std::vector<DynState> dyn_in(blocks_.size(), DynState{0, 0});
        std::vector<DynState> dyn_out(blocks_.size(), DynState{0, 0});
        bool dyn_changed = true;
        std::size_t dyn_iter = 0;
        while (dyn_changed && dyn_iter++ < 64) {
            dyn_changed = false;
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                if (!blocks_[b].reachable) continue;
                DynState in_state{0, 0};
                if (b == entry_block_) {
                    in_state = DynState{2, 0};
                } else {
                    bool any = false;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable) continue;
                        any = true;
                        in_state = meet_dyn(in_state, dyn_out[p]);
                    }
                    if (!any) in_state = DynState{2, 0};
                }
                const DynState out_state =
                    simulate_dyn_block(b, in_state, false);
                if (!same_dyn(in_state, dyn_in[b]) ||
                    !same_dyn(out_state, dyn_out[b])) {
                    dyn_in[b] = in_state;
                    dyn_out[b] = out_state;
                    dyn_changed = true;
                }
            }
        }
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            if (!blocks_[b].reachable) continue;
            simulate_dyn_block(b, dyn_in[b], true);
        }
    }

    struct CandAlloc {
        std::size_t sub_index = kNpos;
        u32 bytes = 0;
    };
    std::vector<CandAlloc> unaligned_cands;
    std::unordered_map<std::size_t, std::size_t> unaligned_cand_by_sub;
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& sub = insns_[i];
            if (sub.op != Op::Sub || !is_sub_add_esp_imm(sub) ||
                sub.lock || sub.rep != 0 ||
                sub.seg_override != SegOverride::None ||
                states_[i].reserve_slots > 0) {
                continue;
            }
            const std::int64_t delta = esp_imm_delta(sub);
            if (delta <= 0 || delta > 4 * 256) continue;
            const u32 aligned_bytes = static_cast<u32>((delta + 3) & ~3);
            const bool is_aligned_4 = (delta % 4) == 0;
            if (frame_recognized() && !states_[i].prologue) {
                const std::size_t alloc_idx = esp_slot_allocs_.size();
                EspSlotAlloc alloc;
                alloc.sub_index = i;
                alloc.bytes = aligned_bytes;
                alloc.is_aligned_4 = is_aligned_4;
                esp_slot_allocs_.push_back(alloc);
                esp_slot_by_sub_[i] = alloc_idx;
                const std::size_t cand_idx = unaligned_cands.size();
                unaligned_cands.push_back({i, aligned_bytes});
                unaligned_cand_by_sub[i] = cand_idx;
            } else {
                const std::size_t cand_idx = unaligned_cands.size();
                unaligned_cands.push_back({i, aligned_bytes});
                unaligned_cand_by_sub[i] = cand_idx;
            }
        }
    }
    if (esp_slot_by_sub_.empty() && unaligned_cands.empty()) return;

    std::vector<std::vector<ActiveEspAlloc>> cand_in(blocks_.size());
    std::vector<std::vector<ActiveEspAlloc>> cand_out(blocks_.size());
    std::unordered_map<std::size_t, std::size_t> mov_to_cand;
    const auto simulate_cand_block = [&](std::size_t b,
                                         const std::vector<ActiveEspAlloc>& in,
                                         bool record_movs) {
        std::vector<ActiveEspAlloc> active = in;
        for (std::size_t j = blocks_[b].begin; j < blocks_[b].end; ++j) {
            const auto sub_it = unaligned_cand_by_sub.find(j);
            if (sub_it != unaligned_cand_by_sub.end()) {
                active.push_back({sub_it->second, 0});
                continue;
            }
            const DecodedInsn& d = insns_[j];
            if (d.op == Op::Mov && d.operand_count == 2 && !d.lock &&
                d.rep == 0 && d.seg_override == SegOverride::None &&
                d.operands[0].kind == OperandKind::Reg &&
                d.operands[0].reg.cls == RegClass::Gpr32 &&
                d.operands[0].reg.index != 4 &&
                d.operands[0].reg.index != 5 &&
                d.operands[1].kind == OperandKind::Reg &&
                d.operands[1].reg.cls == RegClass::Gpr32 &&
                d.operands[1].reg.index == 4) {
                if (record_movs && !active.empty() &&
                    active.back().push_after == 0) {
                    mov_to_cand[j] = active.back().alloc_index;
                }
                continue;
            }
            if (d.op == Op::Push) {
                if (!active.empty()) ++active.back().push_after;
                continue;
            }
            if (d.op == Op::Pop) {
                if (!active.empty()) {
                    if (active.back().push_after > 0) {
                        --active.back().push_after;
                    } else {
                        active.clear();
                    }
                }
                continue;
            }
            if (d.op == Op::Call || d.op == Op::Leave ||
                is_sub_add_esp_imm(d) || is_mov_esp_ebp(d) ||
                is_lea_esp_ebp_neg(d) || is_mov_ebp_esp(d) ||
                is_unmodeled_stack_effect(d)) {
                active.clear();
                continue;
            }
            bool writes_esp = false;
            for (u8 k = 0; k < d.operand_count; ++k) {
                const Operand& op = d.operands[k];
                if (op.kind == OperandKind::Reg &&
                    (op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16) &&
                    op.reg.index == 4 && op.write) {
                    writes_esp = true;
                    break;
                }
            }
            if (writes_esp) active.clear();
        }
        return active;
    };
    bool cand_changed = true;
    std::size_t cand_iter = 0;
    while (cand_changed && cand_iter++ < 64) {
        cand_changed = false;
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            if (!blocks_[b].reachable) continue;
            std::vector<ActiveEspAlloc> in;
            if (b != entry_block_) {
                bool any = false;
                bool same = true;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable) continue;
                    if (!any) {
                        in = cand_out[p];
                        any = true;
                    } else if (cand_out[p] != in) {
                        bool compat = (cand_out[p].size() == in.size());
                        for (std::size_t k = 0; compat && k < in.size(); ++k) {
                            if (cand_out[p][k].push_after != in[k].push_after ||
                                unaligned_cands[cand_out[p][k].alloc_index]
                                        .bytes !=
                                    unaligned_cands[in[k].alloc_index].bytes) {
                                compat = false;
                            }
                        }
                        if (!compat) {
                            same = false;
                            break;
                        }
                    }
                }
                if (!any || !same) in.clear();
            }
            const std::vector<ActiveEspAlloc> out =
                simulate_cand_block(b, in, false);
            if (in != cand_in[b] || out != cand_out[b]) {
                cand_in[b] = std::move(in);
                cand_out[b] = out;
                cand_changed = true;
            }
        }
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        simulate_cand_block(b, cand_in[b], true);
    }
    for (const auto& kv : mov_to_cand) {
        const std::size_t mov_idx = kv.first;
        const std::size_t cand_idx = kv.second;
        const std::size_t sub_idx = unaligned_cands[cand_idx].sub_index;
        auto sub_it = esp_slot_by_sub_.find(sub_idx);
        if (sub_it == esp_slot_by_sub_.end()) {
            const std::size_t alloc_idx = esp_slot_allocs_.size();
            EspSlotAlloc alloc;
            alloc.sub_index = sub_idx;
            alloc.bytes = unaligned_cands[cand_idx].bytes;
            alloc.is_aligned_4 = true;
            esp_slot_allocs_.push_back(alloc);
            sub_it = esp_slot_by_sub_.emplace(sub_idx, alloc_idx).first;
        }
        esp_slot_by_mov_[mov_idx] = sub_it->second;
    }
}

bool Lowerer::frame_check(Reason* reason, std::string* detail) {
    bool modified = false;
    bool read = false;
    guest_ea modified_ea = 0;
    guest_ea read_ea = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const std::size_t block = block_of_insn(i);
        if (block != kNpos && block < blocks_.size() &&
            !blocks_[block].reachable) {
            continue;
        }
        if (states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        // Unreachable handler restore: downgraded to a local manual spot in
        // check_instruction() instead of failing the whole function. A
        // reachable `mov esp, [ebp-d]` falls through to the fail-closed
        // FrameModified path below.
        if (is_unreachable_frame_reset(i)) continue;
        if (insn.op == Op::Leave) {
            if (!modified) modified_ea = insn.ea;
            modified = true;
        }
        for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
            const Operand& operand = insn.operands[op_index];
            if (operand.kind != OperandKind::Reg) continue;
            if (operand.reg.cls != RegClass::Gpr32 &&
                operand.reg.cls != RegClass::Gpr16) {
                continue;
            }
            if (operand.reg.index != 4 && operand.reg.index != 5) continue;
            if (operand.write) {
                if (!modified) modified_ea = insn.ea;
                modified = true;
            }
            if (operand.read) {
                const bool mapped_frame_base =
                    (operand.reg.index == 5 && frame_recognized()) ||
                    (operand.reg.index == 4 &&
                     (esp_slot_by_mov_.count(i) != 0 ||
                      dyn_esp_read_insns_.count(i) != 0));
                if (!mapped_frame_base) {
                    if (!read) read_ea = insn.ea;
                    read = true;
                }
            }
        }
    }
    if (modified) {
        *reason = Reason::FrameModified;
        *detail = "stack-base register write at " + detail::format_ea_upper(modified_ea);
        return false;
    }
    if (read) {
        *reason = Reason::FrameRegisterRead;
        *detail = "stack-base register read at " + detail::format_ea_upper(read_ea);
        return false;
    }
    return true;
}

TargetInfo Lowerer::resolve_target(guest_ea target) const {
    TargetInfo info;
    info.target_ea = target;
    if (in_.index == nullptr) {
        info.kind = TargetKind::Unknown;
        info.reason = Reason::UnknownTarget;
        info.detail = "no target index; call target " + detail::format_ea_upper(target);
        return info;
    }
    const auto& imports = in_.index->imports;
    const auto import_it = std::lower_bound(
        imports.begin(), imports.end(), target,
        [](const EmitImportThunk& entry, guest_ea value) {
            return entry.entry_ea < value;
        });
    if (import_it != imports.end() && import_it->entry_ea == target) {
        info.kind = TargetKind::Import;
        info.slot_ea = import_it->slot_ea;
        return info;
    }
    const auto& abis = in_.index->abis;
    const auto abi_it = std::lower_bound(
        abis.begin(), abis.end(), target,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (abi_it == abis.end() || abi_it->ea != target) {
        info.kind = TargetKind::Unknown;
        info.reason = Reason::UnknownTarget;
        info.detail = "target " + detail::format_ea_upper(target) + " is not in the group index";
        return info;
    }
    info.kind = TargetKind::Unsupported;
    info.abi = abi_it->abi;
    info.label_only = abi_it->label_only;
    info.reason = Reason::CalleeAbiUnsupported;
    if (abi_it->label_only) {
        info.detail = "target " + detail::format_ea_upper(target) + " is a label-only group";
        return info;
    }
    if (abi_it->abi == nullptr) {
        info.detail = "target " + detail::format_ea_upper(target) + " has no ABI resolution";
        return info;
    }
    if (!abi_it->abi->generated) {
        info.detail = "target " + detail::format_ea_upper(target) + " has no generated ABI";
        if (!abi_it->abi->unsupported_reason.empty()) {
            info.detail += ": " + abi_it->abi->unsupported_reason;
        }
        return info;
    }
    for (const abi::BodyStackArg& arg : abi_it->abi->stack_params) {
        if (!stack_arg_width_supported(arg)) {
            info.detail = "target " + detail::format_ea_upper(target) +
                          " has a stack argument wider than 32 bits";
            return info;
        }
    }
    info.kind = TargetKind::Typed;
    info.reason = Reason::OpUnsupported;
    info.detail.clear();
    return info;
}

bool Lowerer::check_mmx_instruction(std::size_t index) {
    const DecodedInsn& insn = insns_[index];
    InsnState& state = states_[index];
    const auto fail = [&](Reason reason, const std::string& detail) {
        state.manual_pre = true;
        state.pre_reason = reason;
        state.pre_detail = detail;
        return false;
    };
    const MmxDesc* desc = find_mmx_desc(insn.mnemonic);
    if (desc == nullptr) {
        return fail(Reason::FormUnsupported, "not an mmx instruction");
    }
    if (insn.lock) return fail(Reason::AtomicOp, "atomic prefix");
    if (insn.rep != 0) {
        return fail(Reason::FormUnsupported, "rep prefix on mmx instruction");
    }
    if (insn.seg_override != SegOverride::None &&
        !is_fsgs_segment(insn.seg_override)) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return fail(Reason::FormUnsupported, "non-legacy mmx encoding");
    }
    if (desc->kind == MmxKind::Emms) {
        if (insn.operand_count != 0) {
            return fail(Reason::FormUnsupported, "emms operand count");
        }
        return true;
    }
    if (insn.operand_count != 2) {
        return fail(Reason::FormUnsupported, "mmx operand count");
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    const auto reg_is = [](const Operand& operand, RegClass cls) {
        return operand.kind == OperandKind::Reg && operand.reg.cls == cls;
    };
    const auto mm_is = [&](const Operand& operand) {
        return reg_is(operand, RegClass::Mm);
    };
    const auto mem_is = [](const Operand& operand) {
        return operand.kind == OperandKind::Mem;
    };
    const auto immediate_is = [](const Operand& operand) {
        return operand.kind == OperandKind::Imm;
    };

    // Shared two-operand validation: only MMX registers, 32-bit GPRs, a
    // memory operand and (for shifts) an 8-bit immediate are permitted.  Each
    // memory operand is planned here, which also enforces frame-slot bounds.
    for (u8 i = 0; i < 2; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind == OperandKind::Reg) {
            if (operand.reg.cls == RegClass::Mm) {
                if (operand.reg.index >= 8) {
                    return fail(Reason::FormUnsupported, "mmx register index");
                }
                continue;
            }
            if (operand.reg.cls == RegClass::Gpr32) {
                if (operand.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "mmx gpr width");
                }
                continue;
            }
            return fail(Reason::FormUnsupported, "mmx register class");
        }
        if (operand.kind == OperandKind::Mem) {
            const MemPlan plan = plan_memory(insn, operand, false);
            if (!plan.ok) return fail(plan.reason, plan.detail);
            continue;
        }
        if (operand.kind == OperandKind::Imm) continue;
        return fail(Reason::FormUnsupported, "mmx operand kind");
    }

    switch (desc->kind) {
        case MmxKind::Movq: {
            // Zydis reports operand sizes for MMX registers that are not
            // uniformly 64 (e.g. punpcklbw's source is 32), so only memory
            // operands are width-checked; the MMX register class is the
            // semantic key.
            if (mm_is(dst) &&
                (mm_is(src) || (mem_is(src) && src.width_bits == 64))) {
                return true;
            }
            if (mem_is(dst) && dst.width_bits == 64 && mm_is(src)) {
                return true;
            }
            return fail(Reason::FormUnsupported, "movq operand form");
        }
        case MmxKind::Movd: {
            if (mm_is(dst) &&
                ((reg_is(src, RegClass::Gpr32) && src.width_bits == 32) ||
                 (mem_is(src) && src.width_bits == 32))) {
                return true;
            }
            if (((reg_is(dst, RegClass::Gpr32) && dst.width_bits == 32) ||
                 (mem_is(dst) && dst.width_bits == 32)) &&
                mm_is(src)) {
                return true;
            }
            return fail(Reason::FormUnsupported, "movd operand form");
        }
        case MmxKind::Psllw:
        case MmxKind::Psrlw:
        case MmxKind::Psraw:
        case MmxKind::Psrlq: {
            if (!mm_is(dst)) {
                return fail(Reason::FormUnsupported, "mmx shift destination");
            }
            if (mm_is(src)) return true;
            if (mem_is(src)) {
                if (src.width_bits != 64) {
                    return fail(Reason::FormUnsupported, "mmx shift count width");
                }
                return true;
            }
            if (immediate_is(src) && src.imm_width_bits == 8) return true;
            return fail(Reason::FormUnsupported, "mmx shift source");
        }
        case MmxKind::Emms:
            return true;
        default:
            break;
    }

    // Packed bitwise/arithmetic/compare instructions: dst is always an MMX
    // register and src is an MMX register or a 64-bit memory operand.
    if (!mm_is(dst)) {
        return fail(Reason::FormUnsupported, "mmx destination form");
    }
    if (mm_is(src)) return true;
    if (mem_is(src)) {
        if (src.width_bits != 64) {
            return fail(Reason::FormUnsupported, "mmx memory width");
        }
        return true;
    }
    return fail(Reason::FormUnsupported, "mmx source form");
}

bool Lowerer::check_instruction(std::size_t index) {
    const DecodedInsn& insn = insns_[index];
    InsnState& state = states_[index];
    const auto fail = [&](Reason reason, const std::string& detail) {
        state.manual_pre = true;
        state.pre_reason = reason;
        state.pre_detail = detail;
        return false;
    };

    // An unreachable-block SEH handler restore `mov esp, [ebp - d]` is a local
    // manual spot (frame_modified) rather than a whole-function failure.
    if (is_unreachable_frame_reset(index)) {
        return fail(Reason::FrameModified,
                    "stack-base register write at " + detail::format_ea_upper(insn.ea));
    }
    // Entry establisher-frame read of an unreachable ___CxxFrameHandler3
    // funclet: dead block ending in the structured trap, no EspRelative spot.
    if (is_seh_handler_stub_establisher_frame_load(index)) {
        return true;
    }

    const X87Desc* x87 = find_x87_desc(insn.mnemonic);
    if (x87 != nullptr) {
        if (insn.lock) {
            return fail(Reason::AtomicOp, "atomic prefix");
        }
        if (insn.rep != 0 || insn.op == Op::Stosd) {
            return fail(Reason::StringOp, "string instruction");
        }
        if (insn.seg_override != SegOverride::None) {
            return fail(Reason::SegmentOverride, "segment override");
        }
        const X87Action action = classify_x87(insn, *x87);
        if (!action.ok) return fail(action.reason, action.detail);
        if (!x87_native_supported(insn, *x87, action)) {
            return fail(Reason::FpOrVector,
                        "x87 instruction has no native double lowering");
        }
        return true;
    }
    if (is_mmx_instruction(insn)) {
        if (insn.lock) return fail(Reason::AtomicOp, "atomic prefix");
        return check_mmx_instruction(index);
    }
    if (insn.fp_or_vector || insn.op == Op::Fld) {
        return fail(Reason::FpOrVector, "floating-point/vector state");
    }
    const bool atomic_like = is_atomic_like(insn);
    StringOpPlan string_plan;
    if (classify_string_op(insn, &string_plan)) {
        if (!string_op_lowerable(insn, string_plan,
                                 function_contains_std(insns_))) {
            return fail(Reason::StringOp, "string instruction");
        }
        return true;
    }
    if (is_pause_hint(insn) || is_cpuid_insn(insn)) {
        return true;
    }
    if (insn.rep != 0 || insn.op == Op::Stosd) {
        return fail(Reason::StringOp, "string instruction");
    }
    if (insn.seg_override != SegOverride::None &&
        !is_fsgs_segment(insn.seg_override)) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    if (is_fsgs_segment(insn.seg_override)) {
        // FS/GS memory operands are lowered to runtime helpers; LEA ignores
        // the segment prefix (its operand is an offset, not a memory access).
        bool has_mem = false;
        for (u8 i = 0; i < insn.operand_count; ++i) {
            if (insn.operands[i].kind == OperandKind::Mem) has_mem = true;
        }
        if (!has_mem) {
            return fail(Reason::SegmentOverride, "segment override");
        }
    }
    if (insn.op == Op::Call) {
        // Direct calls are gated at emission time, when the pending stack
        // arguments are known (P0.2). Indirect calls (S2c) are decided by
        // analyze_indirect_calls(), which validates the target form too.
        return true;
    }
    if (insn.op == Op::Jmp || insn.op == Op::Jcc || insn.op == Op::Ret ||
        insn.op == Op::Int3) {
        // Control transfers are handled by handle_control (manual branches
        // become explicit spots there).
        if (insn.op == Op::Ret && insn.operand_count > 1) {
            return fail(Reason::FormUnsupported, "ret operand count");
        }
        if (insn.op == Op::Ret && insn.operand_count == 1) {
            if (insn.operands[0].kind != OperandKind::Imm ||
                insn.operands[0].width_bits != 16) {
                return fail(Reason::FormUnsupported, "ret immediate");
            }
        }
        return true;
    }
    if (!op_supported(insn.op) && !atomic_like) {
        return fail(Reason::OpUnsupported,
                    std::string("unsupported op ") + op_name(insn.op));
    }
    if (insn.op == Op::Leave) {
        return true;
    }

    const bool is_lea = insn.op == Op::Lea;
    for (u8 i = 0; i < insn.operand_count; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind == OperandKind::Pointer) {
            return fail(Reason::FormUnsupported, "pointer operand");
        }
        if (operand.kind == OperandKind::Reg) {
            if (!is_reg_class_supported(operand.reg)) {
                return fail(Reason::FormUnsupported, "register class");
            }
            const u8 expected =
                operand.reg.cls == RegClass::Gpr8
                    ? 8
                    : (operand.reg.cls == RegClass::Gpr16 ? 16 : 32);
            if (operand.width_bits != expected) {
                return fail(Reason::FormUnsupported, "register width");
            }
        }
        if (operand.kind == OperandKind::Mem) {
            const MemPlan plan = plan_memory(insn, operand, is_lea);
            if (!plan.ok) return fail(plan.reason, plan.detail);
        }
    }

    if (atomic_like) {
        if (!is_supported_atomic_form(insn)) {
            return fail(Reason::AtomicOp, "atomic form not supported");
        }
        for (u8 i = 0; i < insn.operand_count; ++i) {
            if (insn.operands[i].kind != OperandKind::Mem) continue;
            const MemPlan plan = plan_memory(insn, insn.operands[i], false);
            if (!plan.ok) return fail(plan.reason, plan.detail);
            if (plan.kind != MemPlan::Kind::General) {
                return fail(Reason::AtomicOp, "atomic memory location");
            }
        }
        return true;
    }

    const auto is_reg = [](const Operand& operand) {
        return operand.kind == OperandKind::Reg;
    };
    const auto is_mem = [](const Operand& operand) {
        return operand.kind == OperandKind::Mem;
    };
    const auto is_imm = [](const Operand& operand) {
        return operand.kind == OperandKind::Imm;
    };
    const auto width_ok = [](u8 width) {
        return width == 8 || width == 16 || width == 32;
    };

    switch (insn.op) {
        case Op::Nop:
            return true;
        case Op::Not: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "not operand count");
            }
            const Operand& dst = insn.operands[0];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "not destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "not width");
            }
            return true;
        }
        case Op::Cdq:
            if (insn.operand_count != 0) {
                return fail(Reason::FormUnsupported, "cdq operands");
            }
            return true;
        case Op::Mov: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "mov operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst)) || is_imm(dst)) {
                return fail(Reason::FormUnsupported, "mov destination");
            }
            const u8 width = dst.width_bits;
            if (!width_ok(width)) {
                return fail(Reason::FormUnsupported, "mov width");
            }
            if (is_imm(src)) return true;
            if (is_mem(src) && is_mem(dst)) {
                return fail(Reason::FormUnsupported, "memory-to-memory mov");
            }
            if ((is_reg(src) || is_mem(src)) && src.width_bits != width) {
                return fail(Reason::FormUnsupported, "mov source width");
            }
            return true;
        }
        case Op::Movzx: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "movzx operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || (dst.reg.cls != RegClass::Gpr32 &&
                                 dst.reg.cls != RegClass::Gpr16)) {
                return fail(Reason::FormUnsupported, "movzx destination");
            }
            if (is_reg(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movzx source width");
                }
                return true;
            }
            if (is_mem(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movzx source width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "movzx source");
        }
        case Op::Movsx: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "movsx operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || (dst.reg.cls != RegClass::Gpr32 &&
                                 dst.reg.cls != RegClass::Gpr16)) {
                return fail(Reason::FormUnsupported, "movsx destination");
            }
            if (is_reg(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movsx source width");
                }
                return true;
            }
            if (is_mem(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movsx source width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "movsx source");
        }
        case Op::Lea: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "lea operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || dst.reg.cls != RegClass::Gpr32) {
                return fail(Reason::FormUnsupported, "lea destination");
            }
            if (!is_mem(src)) {
                return fail(Reason::FormUnsupported, "lea source");
            }
            return true;
        }
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Adc: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "binary operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "binary destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "binary width");
            }
            if (insn.op == Op::Adc && dst.width_bits != 32) {
                return fail(Reason::FormUnsupported, "adc width");
            }
            if (is_imm(src)) {
                if (insn.op == Op::Adc && src.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "adc immediate width");
                }
                return true;
            }
            if ((is_reg(src) || is_mem(src)) && src.width_bits != dst.width_bits) {
                return fail(Reason::FormUnsupported, "binary source width");
            }
            if (is_imm(src) || is_reg(src) || is_mem(src)) return true;
            return fail(Reason::FormUnsupported, "binary source");
        }
        case Op::Inc:
        case Op::Dec:
        case Op::Neg: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "unary operand count");
            }
            const Operand& dst = insn.operands[0];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "unary destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "unary width");
            }
            return true;
        }
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "shift operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "shift destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "shift width");
            }
            if (is_reg(src)) {
                // x86 variable shifts use CL. Other register counts are not a
                // form the decoder can produce for these opcodes.
                if (src.reg.cls != RegClass::Gpr8 || src.reg.index != 1) {
                    return fail(Reason::FormUnsupported,
                                "variable shift count register");
                }
                return true;
            }
            if (!is_imm(src)) {
                return fail(Reason::FormUnsupported, "shift count form");
            }
            return true;
        }
        case Op::Shld:
        case Op::Shrd: {
            if (insn.operand_count != 3) {
                return fail(Reason::FormUnsupported,
                            "double shift operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const Operand& count = insn.operands[2];
            if (!is_reg(dst) || dst.reg.cls != RegClass::Gpr32 ||
                dst.width_bits != 32) {
                return fail(Reason::FormUnsupported,
                            "double shift destination");
            }
            if (!is_reg(src) || src.reg.cls != RegClass::Gpr32 ||
                src.width_bits != 32) {
                return fail(Reason::FormUnsupported, "double shift source");
            }
            if (is_reg(count)) {
                if (count.reg.cls != RegClass::Gpr8 || count.reg.index != 1) {
                    return fail(Reason::FormUnsupported,
                                "double shift count register");
                }
                return true;
            }
            if (!is_imm(count) || count.imm_relative) {
                return fail(Reason::FormUnsupported,
                            "double shift count form");
            }
            return true;
        }
        case Op::Rcr: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "rcr operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& count = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst)) || dst.width_bits != 32) {
                return fail(Reason::FormUnsupported, "rcr destination");
            }
            if (!is_imm(count) || count.imm_relative) {
                return fail(Reason::FormUnsupported, "rcr count form");
            }
            return true;
        }
        case Op::Sahf:
        case Op::Xlat: {
            if (insn.operand_count != 0) {
                return fail(Reason::FormUnsupported,
                            insn.op == Op::Sahf ? "sahf operand count"
                                                : "xlat operand count");
            }
            if (insn.address_size_override ||
                insn.address_width_bits != 32) {
                return fail(Reason::FormUnsupported, "address width");
            }
            return true;
        }
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "bit test operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& bit = insn.operands[1];
            if (is_reg(dst)) {
                if (dst.reg.cls != RegClass::Gpr32 ||
                    dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bit test destination");
                }
            } else if (is_mem(dst)) {
                if (dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bit test memory width");
                }
            } else {
                return fail(Reason::FormUnsupported,
                            "bit test destination");
            }
            if (is_reg(bit)) {
                if (bit.reg.cls != RegClass::Gpr32 || bit.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bit test index register");
                }
                return true;
            }
            if (!is_imm(bit) || bit.imm_relative) {
                return fail(Reason::FormUnsupported, "bit test index form");
            }
            return true;
        }
        case Op::Cwde:
        case Op::Cbw:
        case Op::Cwd:
        case Op::Bswap: {
            if (insn.op == Op::Bswap) {
                if (insn.operand_count != 1) {
                    return fail(Reason::FormUnsupported,
                                "bswap operand count");
                }
                const Operand& dst = insn.operands[0];
                if (!is_reg(dst) || dst.reg.cls != RegClass::Gpr32 ||
                    dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bswap destination");
                }
                return true;
            }
            if (insn.operand_count != 0) {
                return fail(Reason::FormUnsupported,
                            "sign extension operand count");
            }
            if (insn.op == Op::Cwde && insn.operand_size_override) {
                return fail(Reason::FormUnsupported,
                            "cwde operand size override");
            }
            if ((insn.op == Op::Cbw || insn.op == Op::Cwd) &&
                !insn.operand_size_override) {
                return fail(Reason::FormUnsupported,
                            "16-bit sign extension form");
            }
            return true;
        }
        case Op::Setcc: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "setcc operand count");
            }
            const Operand& dst = insn.operands[0];
            if (is_reg(dst)) {
                if (dst.reg.cls != RegClass::Gpr8) {
                    return fail(Reason::FormUnsupported, "setcc destination");
                }
                return true;
            }
            if (is_mem(dst)) {
                if (dst.width_bits != 8) {
                    return fail(Reason::FormUnsupported, "setcc width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "setcc destination");
        }
        case Op::Imul: {
            if (insn.operand_count == 1) {
                const Operand& src = insn.operands[0];
                if (is_reg(src)) {
                    if (src.reg.cls != RegClass::Gpr32 ||
                        src.width_bits != 32) {
                        return fail(Reason::FormUnsupported,
                                    "imul source width");
                    }
                    return true;
                }
                if (is_mem(src)) {
                    if (src.width_bits != 32) {
                        return fail(Reason::FormUnsupported,
                                    "imul memory width");
                    }
                    return true;
                }
                return fail(Reason::FormUnsupported, "imul source");
            }
            if (insn.operand_count != 2 && insn.operand_count != 3) {
                return fail(Reason::FormUnsupported, "imul operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || (dst.reg.cls != RegClass::Gpr32 &&
                                 dst.reg.cls != RegClass::Gpr16)) {
                return fail(Reason::FormUnsupported, "imul destination");
            }
            if (is_reg(src)) {
                if (src.width_bits != dst.width_bits) {
                    return fail(Reason::FormUnsupported, "imul source width");
                }
            } else if (is_mem(src)) {
                if (src.width_bits != dst.width_bits) {
                    return fail(Reason::FormUnsupported, "imul memory width");
                }
            } else {
                return fail(Reason::FormUnsupported, "imul source");
            }
            if (insn.operand_count == 3) {
                const Operand& imm = insn.operands[2];
                if (!is_imm(imm) || imm.width_bits != 32 ||
                    (imm.imm_width_bits != 8 && imm.imm_width_bits != 32)) {
                    return fail(Reason::FormUnsupported, "imul immediate");
                }
            }
            return true;
        }
        case Op::Mul:
        case Op::Div:
        case Op::Idv: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "mul operand count");
            }
            const Operand& src = insn.operands[0];
            if (is_reg(src)) {
                if (src.reg.cls != RegClass::Gpr32) {
                    return fail(Reason::FormUnsupported, "mul source width");
                }
                return true;
            }
            if (is_mem(src)) {
                if (src.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "mul memory width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "mul source");
        }
        case Op::Push: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "push operand count");
            }
            const Operand& src = insn.operands[0];
            if (is_reg(src)) {
                if (src.reg.cls != RegClass::Gpr32 &&
                    src.reg.cls != RegClass::Gpr16) {
                    return fail(Reason::FormUnsupported, "push register width");
                }
                return true;
            }
            if (is_imm(src)) return true;
            if (is_mem(src)) {
                if (src.width_bits != 16 && src.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "push memory width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "push operand");
        }
        case Op::Pop: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "pop operand count");
            }
            const Operand& dst = insn.operands[0];
            if (is_reg(dst)) {
                if (dst.reg.cls != RegClass::Gpr32 &&
                    dst.reg.cls != RegClass::Gpr16) {
                    return fail(Reason::FormUnsupported, "pop register width");
                }
                return true;
            }
            if (is_mem(dst)) {
                if (dst.width_bits != 16 && dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "pop memory width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "pop operand");
        }
        default:
            return fail(Reason::OpUnsupported,
                        std::string("unsupported op ") + op_name(insn.op));
    }
}

// Entry-ESP depth (D = current ESP - entry ESP). Only a function with a
// CFG-proven, consistent D at a program point can map an [esp+disp] access
// back to a declared entry stack argument slot (frameless only; see
// classify_esp_stack_arg) or prove ESP == entry ESP at a tail `jmp`
// (emit_tail_call entry-stack forwarding, also for StandardEbp/EhEbp).
// Anything unknown (join conflict, unmodelled stack write, call with unknown
// cleanup, unreachable block, non-convergence) stays unknown and keeps the
// previous fail-closed classification.
void Lowerer::analyze_esp_depth() {
    esp_depth_active_ = false;
    esp_delta_before_.assign(insns_.size(), 0);
    esp_delta_known_.assign(insns_.size(), false);
    if (in_.facts == nullptr ||
        (in_.facts->frame != abi::BodyFrameKind::Frameless &&
         in_.facts->frame != abi::BodyFrameKind::StandardEbp &&
         in_.facts->frame != abi::BodyFrameKind::EhEbp)) {
        return;
    }
    esp_depth_active_ = true;
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    if (n == 0 || nb == 0 || entry_block_ == kNpos ||
        entry_block_ >= nb) {
        esp_depth_active_ = false;
        return;
    }
    // Three-point lattice: 0 = bottom (no value seen yet), 1 = known delta,
    // 2 = top (conflict / unknown). Bottom lets a loop header start from its
    // entry edge and only turns top when a back edge actually disagrees;
    // top is absorbing and fail-closed.
    struct DepthState {
        int kind = 0;
        std::int64_t delta = 0;
    };
    const auto known_state = [](std::int64_t delta) {
        DepthState s;
        s.kind = 1;
        s.delta = delta;
        return s;
    };
    const auto top_state = []() {
        DepthState s;
        s.kind = 2;
        return s;
    };
    const auto same_state = [](const DepthState& a, const DepthState& b) {
        return a.kind == b.kind && (a.kind != 1 || a.delta == b.delta);
    };
    const auto meet_state = [](const DepthState& a, const DepthState& b) {
        if (a.kind == 0) return b;
        if (b.kind == 0) return a;
        if (a.kind == 2 || b.kind == 2) return DepthState{2, 0};
        if (a.delta == b.delta) return a;
        return DepthState{2, 0};
    };
    // stack_width_bits is the stack-pointer width, not the push/pop operand
    // width. A 16-bit `push ax` / `pop ax` (66 prefix) in 32-bit code must
    // not be charged 4 bytes; only plain 32-bit pushes/pops are modelled.
    // A 32-bit `push imm8` is sign-extended and still moves ESP by 4.
    const auto stack_bytes = [](const DecodedInsn& insn,
                                std::int64_t* bytes) -> bool {
        if (insn.stack_width_bits != 0 && insn.stack_width_bits != 32) {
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
            mem.base.index == 4;
        const bool index_esp =
            mem.has_index && mem.index.cls == RegClass::Gpr32 &&
            mem.index.index == 4;
        return base_esp || index_esp;
    };
    const auto transfer = [&](std::size_t idx, DepthState state) {
        const DecodedInsn& insn = insns_[idx];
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
                    insn.operands[0].reg.index == 4) {
                    // pop esp / pop sp assigns a new stack pointer value.
                    return top_state();
                }
                if (insn.operand_count == 1 &&
                    mem_uses_esp(insn.operands[0])) {
                    // POP's memory EA is evaluated after the increment.
                    return top_state();
                }
                std::int64_t bytes = 0;
                if (!stack_bytes(insn, &bytes)) return top_state();
                state.delta += bytes;
                return state;
            }
            case Op::Call: {
                bool known = false;
                const u32 words = callee_stack_effect(idx, &known);
                if (!known) return top_state();
                state.delta += static_cast<std::int64_t>(words) * 4;
                return state;
            }
            case Op::Leave:
                return top_state();
            default:
                break;
        }
        if (is_unmodeled_stack_effect(insn)) return top_state();
        if (is_self_mov_noop_insn(insn) || is_self_lea_noop_insn(insn)) {
            return state;
        }
        if (is_sub_add_esp_imm(insn)) {
            // esp_imm_delta is a depth increase; D moves the other way.
            state.delta -= esp_imm_delta(insn);
            return state;
        }
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind != OperandKind::Reg || !op.write) continue;
            if (op.reg.cls != RegClass::Gpr32 &&
                op.reg.cls != RegClass::Gpr16) {
                continue;
            }
            if (op.reg.index == 4) return top_state();
        }
        return state;
    };
    std::vector<DepthState> block_in(nb);
    std::vector<DepthState> block_out(nb);
    bool changed = true;
    std::size_t iterations = 0;
    const std::size_t limit = nb * 8u + 64u;
    bool converged = false;
    while (changed) {
        if (iterations++ > limit) break;
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            DepthState in;
            if (b == entry_block_) in = known_state(0);
            for (const std::size_t pred : block_preds_[b]) {
                if (pred >= nb || !blocks_[pred].reachable) continue;
                in = meet_state(in, block_out[pred]);
            }
            if (!same_state(in, block_in[b])) {
                block_in[b] = in;
                changed = true;
            }
            DepthState out = in;
            if (blocks_[b].end > n) out = top_state();
            for (std::size_t i = blocks_[b].begin;
                 out.kind != 2 && i < blocks_[b].end && i < n; ++i) {
                out = transfer(i, out);
            }
            if (!same_state(out, block_out[b])) {
                block_out[b] = out;
                changed = true;
            }
        }
        converged = !changed;
    }
    if (!converged) {
        esp_delta_known_.assign(n, false);
        return;
    }
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        DepthState state = block_in[b];
        for (std::size_t i = blocks_[b].begin;
             i < blocks_[b].end && i < n; ++i) {
            bool before_known = state.kind == 1;
            if (before_known && insns_[i].op == Op::Pop &&
                insns_[i].operand_count == 1 &&
                mem_uses_esp(insns_[i].operands[0])) {
                before_known = false;
            }
            esp_delta_known_[i] = before_known;
            if (before_known) esp_delta_before_[i] = state.delta;
            state = transfer(i, state);
        }
    }
}

bool Lowerer::std_stack_anchors_active() const {
    return in_.facts != nullptr &&
           (in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
            eh_plain_frame()) &&
           in_.facts->frame_recognized && !fuzzy_sp_aligned() &&
           stack_rel_valid_ &&
           stack_rel_before_.size() == insns_.size();
}

bool Lowerer::eh_plain_frame() const {
    return in_.facts != nullptr &&
           in_.facts->frame == abi::BodyFrameKind::EhEbp &&
           in_.facts->eh_plain_prologue;
}

bool Lowerer::std_esp_relation_known(std::size_t index,
                                     std::int64_t* ebp_delta) const {
    if (!std_stack_anchors_active() || index >= stack_rel_before_.size()) {
        return false;
    }
    const StackRelation& rel = stack_rel_before_[index];
    if (rel.anchor != 1) return false;
    *ebp_delta = rel.delta;
    return true;
}

bool Lowerer::std_esp_mem_to_ebp(std::size_t index, const MemOperand& mem,
                                 std::int32_t* ebp_disp) const {
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index && mem.index.cls == RegClass::Gpr32 &&
        (mem.index.index == 4 || mem.index.index == 5)) {
        return false;
    }
    std::int64_t delta = 0;
    if (!std_esp_relation_known(index, &delta)) return false;
    const std::int64_t coord = delta + static_cast<std::int64_t>(mem.disp);
    if (coord < std::numeric_limits<std::int32_t>::min() ||
        coord > std::numeric_limits<std::int32_t>::max()) {
        return false;
    }
    *ebp_disp = static_cast<std::int32_t>(coord);
    return true;
}

// StandardEbp / plain-prologue EhEbp stack-relation analysis (unified ESP/EBP
// address model).
//
// The relation is "ESP = anchor + delta" before each instruction and is
// independent of the legacy esp_delta_* fields (which stay untouched so the
// pending/EspSlot consumers keep their previous coordinates). Only
// StandardEbp frames and EhEbp frames whose own prologue established the EBP
// frame (eh_plain_prologue) that are not fuzzy participate; helper EhEbp,
// frameless and fuzzy functions keep their existing paths. The static
// __alloca_probe
// prologue allocation is part of the relation (so ESP/EBP stay consistent)
// but never feeds the frame size D.
void Lowerer::analyze_stack_relations() {
    stack_rel_before_.clear();
    stack_rel_valid_ = false;
    if (in_.facts == nullptr ||
        !(in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
          eh_plain_frame()) ||
        !in_.facts->frame_recognized || fuzzy_sp_aligned()) {
        return;
    }
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    if (n == 0 || nb == 0 || entry_block_ == kNpos || entry_block_ >= nb) {
        return;
    }
    struct RelState {
        // 0 = unvisited, 1 = known (anchor + delta), 2 = unknown.
        u8 kind = 0;
        u8 anchor = 0;  // 1 = EBP frame base, 2 = entry ESP, 3 = dyn_esp
        std::int64_t delta = 0;
    };
    const auto unknown_state = []() {
        RelState s;
        s.kind = 2;
        return s;
    };
    const auto same_rel = [](const RelState& a, const RelState& b) {
        return a.kind == b.kind &&
               (a.kind != 1 ||
                (a.anchor == b.anchor && a.delta == b.delta));
    };
    const auto meet_rel = [](RelState a, RelState b) {
        if (a.kind == 0) return b;
        if (b.kind == 0) return a;
        if (a.kind == 2 || b.kind == 2) return RelState{2, 0, 0};
        if (a.anchor == b.anchor && a.delta == b.delta) return a;
        return RelState{2, 0, 0};
    };
    const auto stack_bytes = [](const DecodedInsn& insn,
                                std::int64_t* bytes) -> bool {
        if (insn.stack_width_bits != 0 && insn.stack_width_bits != 32) {
            return false;
        }
        if (insn.operand_width_bits != 32) return false;
        if (insn.operand_count != 1) return false;
        const Operand& op = insn.operands[0];
        if (insn.op == Op::Push) {
            const bool plain32 = op.width_bits == 32;
            const bool imm8 =
                op.kind == OperandKind::Imm && op.width_bits == 8;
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
            mem.base.index == 4;
        const bool index_esp =
            mem.has_index && mem.index.cls == RegClass::Gpr32 &&
            mem.index.index == 4;
        return base_esp || index_esp;
    };
    const auto transfer = [&](std::size_t idx, RelState state) {
        if (state.kind != 1) return state;
        const DecodedInsn& insn = insns_[idx];
        if (is_lea_esp_esp(insn)) return state;
        if (is_mov_ebp_esp(insn)) {
            // EBP is installed from the current ESP: the frame base becomes
            // the anchor and ESP is exactly EBP.
            if (state.anchor == 1 || state.anchor == 2) {
                state.anchor = 1;
                state.delta = 0;
                return state;
            }
            return unknown_state();
        }
        if (is_mov_esp_ebp(insn)) {
            state.anchor = 1;
            state.delta = 0;
            return state;
        }
        if (insn.op == Op::Call) {
            if (insn.branch == BranchKind::Direct && insn.branch_target) {
                const guest_ea target = *insn.branch_target;
                if (target == kAllocaProbe16Ea) {
                    state.anchor = 3;
                    state.delta = 0;
                    return state;
                }
                if (target == kAllocaProbe8Ea) return unknown_state();
                if (target == kAllocaProbeEa) {
                    if (idx >= states_.size() || !states_[idx].structural) {
                        return unknown_state();
                    }
                    // The structural prologue probe shape is
                    // `mov eax, imm; ...; call __alloca_probe`; only that
                    // recognized shape contributes its static allocation.
                    std::int64_t probe_bytes = 0;
                    bool found = false;
                    for (std::size_t j = idx; j-- > 0;) {
                        if (j >= states_.size()) break;
                        const DecodedInsn& prev = insns_[j];
                        if (prev.op == Op::Call || prev.op == Op::Jmp ||
                            prev.op == Op::Jcc || prev.op == Op::Ret) {
                            break;
                        }
                        if (prev.op == Op::Mov && prev.operand_count == 2 &&
                            prev.operands[0].kind == OperandKind::Reg &&
                            prev.operands[0].reg.cls == RegClass::Gpr32 &&
                            prev.operands[0].reg.index == 0 &&
                            prev.operands[1].kind == OperandKind::Imm) {
                            if (states_[j].structural) {
                                probe_bytes = static_cast<std::int64_t>(
                                    static_cast<std::uint32_t>(
                                        prev.operands[1].imm));
                                found = true;
                            }
                            break;
                        }
                        if (prev.op == Op::Push ||
                            is_sub_add_esp_imm(prev)) {
                            continue;
                        }
                        if ((prev.gpr_write_mask & gpr_bit(0)) != 0) break;
                    }
                    if (!found) return unknown_state();
                    state.delta -= probe_bytes;
                    return state;
                }
            }
            // All other calls (direct, and non-direct calls whose target
            // resolves to an Import contract / GroupFunction body ABI)
            // contribute the stack effect of the resolved target ABI.
            // Unresolved targets and unavailable ABIs stay fail-closed.
            bool known = false;
            const u32 words = callee_stack_effect(idx, &known);
            if (!known) return unknown_state();
            state.delta += static_cast<std::int64_t>(words) * 4;
            return state;
        }
        switch (insn.op) {
            case Op::Push: {
                std::int64_t bytes = 0;
                if (!stack_bytes(insn, &bytes)) return unknown_state();
                state.delta -= bytes;
                return state;
            }
            case Op::Pop: {
                if (insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32 &&
                    insn.operands[0].reg.index == 5) {
                    // pop ebp restores the caller frame pointer.
                    return unknown_state();
                }
                if (insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    (insn.operands[0].reg.cls == RegClass::Gpr32 ||
                     insn.operands[0].reg.cls == RegClass::Gpr16) &&
                    insn.operands[0].reg.index == 4) {
                    return unknown_state();
                }
                if (insn.operand_count == 1 &&
                    mem_uses_esp(insn.operands[0])) {
                    return unknown_state();
                }
                std::int64_t bytes = 0;
                if (!stack_bytes(insn, &bytes)) return unknown_state();
                state.delta += bytes;
                return state;
            }
            case Op::Leave:
            case Op::Ret:
                return unknown_state();
            default:
                break;
        }
        if (is_unmodeled_stack_effect(insn)) return unknown_state();
        if (is_sub_add_esp_imm(insn)) {
            state.delta -= esp_imm_delta(insn);
            return state;
        }
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind != OperandKind::Reg || !op.write) continue;
            if (op.reg.cls != RegClass::Gpr32 &&
                op.reg.cls != RegClass::Gpr16) {
                continue;
            }
            if (op.reg.index == 4 || op.reg.index == 5) {
                return unknown_state();
            }
        }
        return state;
    };

    std::vector<RelState> block_in(nb);
    std::vector<RelState> block_out(nb);
    bool changed = true;
    std::size_t iterations = 0;
    const std::size_t limit = nb * 8u + 64u;
    bool converged = false;
    while (changed) {
        if (iterations++ > limit) break;
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            RelState in;
            if (b == entry_block_) {
                in = RelState{1, 2, 0};  // ESP == entry ESP
            }
            for (const std::size_t pred : block_preds_[b]) {
                if (pred >= nb || !blocks_[pred].reachable) continue;
                in = meet_rel(in, block_out[pred]);
            }
            if (!same_rel(in, block_in[b])) {
                block_in[b] = in;
                changed = true;
            }
            RelState out = in;
            if (blocks_[b].end > n) out = unknown_state();
            for (std::size_t i = blocks_[b].begin;
                 out.kind != 2 && i < blocks_[b].end && i < n; ++i) {
                out = transfer(i, out);
            }
            if (!same_rel(out, block_out[b])) {
                block_out[b] = out;
                changed = true;
            }
        }
        converged = !changed;
    }
    if (!converged) return;
    stack_rel_before_.assign(n, StackRelation{});
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        RelState state = block_in[b];
        for (std::size_t i = blocks_[b].begin;
             i < blocks_[b].end && i < n; ++i) {
            if (state.kind == 1) {
                stack_rel_before_[i].anchor = state.anchor;
                stack_rel_before_[i].delta = state.delta;
            }
            state = transfer(i, state);
        }
    }
    stack_rel_valid_ = true;
}

// Must-defined GPR analysis over the decoded CFG: gpr_def_before_[i] is the
// mask of tracked GPRs (eax/ecx/edx/ebx/esi/edi) that every reachable path
// from entry has written with a full 32-bit definition before instruction i
// executes. Structural instructions are skipped (the emitter does not assign
// their decoded destination), manual instructions define all their written
// GPRs to zero, and calls do not count as register definitions (the generated
// local for ECX/EDX is not rewritten by a call). Non-convergence leaves every
// reachable block at mask 0 (fail-closed for register-input forwarding).
void Lowerer::analyze_gpr_definitions() {
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    gpr_def_before_.assign(n, 0);
    if (n == 0 || nb == 0) return;
    const u8 kTracked = static_cast<u8>(
        gpr_bit(0) | gpr_bit(1) | gpr_bit(2) | gpr_bit(3) | gpr_bit(6) |
        gpr_bit(7));
    std::vector<u8> defs(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i < states_.size() && states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        if (i < states_.size() && states_[i].manual_pre) {
            defs[i] = static_cast<u8>(insn.gpr_write_mask & kTracked);
            continue;
        }
        u8 def = 0;
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind == OperandKind::Reg && op.write &&
                op.reg.cls == RegClass::Gpr32 && op.width_bits == 32 &&
                op.reg.index < 8) {
                def |= gpr_bit(op.reg.index);
            }
        }
        if (insn.operand_width_bits == 32) {
            switch (insn.op) {
                case Op::Mul:
                case Op::Div:
                case Op::Idv:
                    def |= static_cast<u8>(gpr_bit(0) | gpr_bit(2));
                    break;
                case Op::Imul:
                    if (insn.operand_count <= 1) {
                        def |= static_cast<u8>(gpr_bit(0) | gpr_bit(2));
                    }
                    break;
                case Op::Cdq:
                    def |= gpr_bit(2);
                    break;
                case Op::Cwde:
                    def |= gpr_bit(0);
                    break;
                default:
                    break;
            }
        }
        defs[i] = static_cast<u8>(def & kTracked);
    }
    std::vector<u8> block_in(nb, 0);
    std::vector<u8> block_out(nb, 0);
    for (std::size_t b = 0; b < nb; ++b) {
        if (blocks_[b].reachable) block_in[b] = kTracked;
    }
    if (entry_block_ < nb && blocks_[entry_block_].reachable) {
        block_in[entry_block_] = 0;
    }
    bool changed = true;
    std::size_t iterations = 0;
    while (changed && iterations++ < nb * 8u + 64u) {
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            u8 in = 0;
            if (b != entry_block_) {
                in = kTracked;
                bool any = false;
                for (const std::size_t pred : block_preds_[b]) {
                    if (pred >= nb || !blocks_[pred].reachable) continue;
                    if (!any) {
                        in = block_out[pred];
                        any = true;
                    } else {
                        in &= block_out[pred];
                    }
                }
                if (!any) in = kTracked;
            }
            if (in != block_in[b]) {
                block_in[b] = in;
                changed = true;
            }
            u8 out = in;
            const std::size_t begin = blocks_[b].begin;
            const std::size_t end = std::min(blocks_[b].end, n);
            for (std::size_t i = begin; i < end; ++i) out |= defs[i];
            if (out != block_out[b]) {
                block_out[b] = out;
                changed = true;
            }
        }
    }
    const bool converged = !changed;
    for (std::size_t b = 0; b < nb; ++b) {
        u8 state = (blocks_[b].reachable && converged) ? block_in[b] : 0;
        const std::size_t begin = blocks_[b].begin;
        const std::size_t end = std::min(blocks_[b].end, n);
        for (std::size_t i = begin; i < end; ++i) {
            gpr_def_before_[i] = state;
            state |= defs[i];
        }
    }
}

// Must-defined GPR analysis for indirect-call target registers: unlike the
// tail-jump-only gpr_def_before_ above, this seeds the caller ABI's declared
// entry registers and counts call return-kind definitions. A register is set
// only when every reachable path from the entry has defined it; each block
// entry is the intersection of all reachable predecessor outs (must-def).
// Non-convergence leaves every reachable instruction undefined (fail closed).
void Lowerer::analyze_call_target_definitions() {
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    call_target_def_before_.assign(n, 0);
    if (n == 0 || nb == 0) return;
    const u8 kTracked = static_cast<u8>(
        gpr_bit(0) | gpr_bit(1) | gpr_bit(2) | gpr_bit(3) | gpr_bit(6) |
        gpr_bit(7));
    std::vector<u8> defs(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op == Op::Call) {
            u8 def = 0;
            if (insn.branch == BranchKind::Direct &&
                insn.branch_target.has_value() &&
                is_divmod64_helper(*insn.branch_target)) {
                def = static_cast<u8>(gpr_bit(0) | gpr_bit(1) | gpr_bit(2) |
                                      gpr_bit(3));
            } else {
                switch (effective_return_kind(call_return_kind(i))) {
                    case abi::ReturnKind::U64:
                        def = static_cast<u8>(gpr_bit(0) | gpr_bit(2));
                        break;
                    case abi::ReturnKind::Void:
                    case abi::ReturnKind::Double:
                        break;
                    case abi::ReturnKind::U32:
                    case abi::ReturnKind::Unknown:
                    default:
                        def = gpr_bit(0);
                        break;
                }
            }
            defs[i] = def;
        } else {
            defs[i] = static_cast<u8>(insn.gpr_write_mask & kTracked);
        }
    }
    u8 entry_seed = 0;
    if (have_abi_ && abi_ != nullptr) {
        if (abi_->eax) entry_seed |= gpr_bit(0);
        if (abi_->ecx) entry_seed |= gpr_bit(1);
        if (abi_->edx) entry_seed |= gpr_bit(2);
        if (abi_->ebx) entry_seed |= gpr_bit(3);
        if (abi_->esi) entry_seed |= gpr_bit(6);
        if (abi_->edi) entry_seed |= gpr_bit(7);
    }
    std::vector<u8> block_in(nb, 0);
    std::vector<u8> block_out(nb, 0);
    // Must-def starts at the top of the lattice so a loop backedge only
    // removes definitions that are truly missing on every path; the entry
    // block is pinned to the declared caller ABI seed below.
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        block_in[b] = kTracked;
        block_out[b] = kTracked;
    }
    bool changed = true;
    std::size_t iterations = 0;
    while (changed && iterations++ < nb * 8u + 64u) {
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            u8 in = 0;
            if (b == entry_block_) {
                in = entry_seed;
            } else {
                bool any = false;
                for (const std::size_t pred : block_preds_[b]) {
                    if (pred >= nb || !blocks_[pred].reachable) continue;
                    if (!any) {
                        in = block_out[pred];
                        any = true;
                    } else {
                        in &= block_out[pred];
                    }
                }
                if (!any) in = kTracked;
            }
            if (in != block_in[b]) {
                block_in[b] = in;
                changed = true;
            }
            u8 out = in;
            const std::size_t begin = blocks_[b].begin;
            const std::size_t end = std::min(blocks_[b].end, n);
            for (std::size_t i = begin; i < end; ++i) out |= defs[i];
            if (out != block_out[b]) {
                block_out[b] = out;
                changed = true;
            }
        }
    }
    const bool converged = !changed;
    for (std::size_t b = 0; b < nb; ++b) {
        u8 state = (blocks_[b].reachable && converged) ? block_in[b] : 0;
        const std::size_t begin = blocks_[b].begin;
        const std::size_t end = std::min(blocks_[b].end, n);
        for (std::size_t i = begin; i < end; ++i) {
            call_target_def_before_[i] = state;
            state |= defs[i];
        }
    }
}

bool Lowerer::classify_esp_stack_arg(const DecodedInsn& insn,
                                     const MemOperand& mem, u8 access_bits,
                                     u32* stack_off,
                                     u8* byte_offset) const {
    if (!esp_depth_active_ || in_.facts == nullptr ||
        in_.facts->frame != abi::BodyFrameKind::Frameless) {
        return false;
    }
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || insn.op == Op::Lea) return false;
    if (mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None) return false;
    if (mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return false;
    }
    const auto index_it = index_by_ea_.find(insn.ea);
    if (index_it == index_by_ea_.end()) return false;
    const std::size_t index = index_it->second;
    if (index >= esp_delta_known_.size() || !esp_delta_known_[index]) {
        return false;
    }
    const std::int64_t rel =
        static_cast<std::int64_t>(mem.disp) + esp_delta_before_[index];
    if (rel < 4) return false;
    const std::int64_t relative = rel - 4;
    if (relative > 0x7fffffffll) return false;
    const u32 offset = static_cast<u32>((relative / 4) * 4);
    const u8 in_slot = static_cast<u8>(relative % 4);
    u32 declared_width = 32;
    if (!find_declared_stack_param(offset, &declared_width)) return false;
    if (declared_width > 32) return false;
    const u8 width = access_bits == 0 ? 32 : access_bits;
    if (width != 8 && width != 16 && width != 32) return false;
    if (static_cast<u32>(in_slot) * 8u + width > 32u) return false;
    *stack_off = offset;
    *byte_offset = in_slot;
    return true;
}

bool Lowerer::classify_esp_x87_stack_arg(const DecodedInsn& insn,
                                         const MemOperand& mem,
                                         u8 access_bits, u32* arg_off,
                                         u8* arg_width, u8* shift_bits) const {
    if (!esp_depth_active_ || in_.facts == nullptr ||
        in_.facts->frame != abi::BodyFrameKind::Frameless) {
        return false;
    }
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || insn.op == Op::Lea) return false;
    if (mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None) return false;
    if (mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return false;
    }
    const auto index_it = index_by_ea_.find(insn.ea);
    if (index_it == index_by_ea_.end()) return false;
    const std::size_t index = index_it->second;
    if (index >= esp_delta_known_.size() || !esp_delta_known_[index]) {
        return false;
    }
    const std::int64_t rel =
        static_cast<std::int64_t>(mem.disp) + esp_delta_before_[index];
    if (rel < 4) return false;
    const std::int64_t relative = rel - 4;
    if (relative > 0x7fffffffll) return false;
    return find_x87_stack_arg(static_cast<u32>(relative), access_bits,
                              arg_off, arg_width, shift_bits);
}

// A write-only [esp+disp] access that lands exactly on a current pending
// slot may be lowered as an assignment to that slot's stable C++ lvalue.
// Entry stack parameters of a frameless function keep precedence, depth must
// be statically known, and 64-bit form is only admitted for x87 stores (two
// adjacent 32-bit slots).
bool Lowerer::esp_pending_alias_info(const DecodedInsn& insn,
                                     const Operand& operand,
                                     std::int64_t* low_depth, u8* lanes,
                                     u8* width_bits) const {
    if (operand.kind != OperandKind::Mem || !operand.write ||
        operand.read) {
        return false;
    }
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    const bool is_x87 = find_x87_desc(insn.mnemonic) != nullptr;
    if (width == 64 && !is_x87) return false;
    const MemOperand& mem = operand.mem;
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if ((mem.disp % 4) != 0) return false;
    const auto it = index_by_ea_.find(insn.ea);
    if (it == index_by_ea_.end()) return false;
    const std::size_t index = it->second;
    if (!esp_depth_active_ || index >= esp_delta_known_.size() ||
        !esp_delta_known_[index]) {
        return false;
    }
    if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::Frameless) {
        if (is_x87) {
            u32 arg_off = 0;
            u8 arg_width = 32;
            u8 shift_bits = 0;
            if (classify_esp_x87_stack_arg(insn, mem, width, &arg_off,
                                           &arg_width, &shift_bits)) {
                return false;
            }
        } else {
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (classify_esp_stack_arg(insn, mem, width, &stack_off,
                                       &byte_offset)) {
                return false;
            }
        }
    }
    *low_depth = esp_delta_before_[index] + mem.disp;
    *lanes = width == 64 ? 2 : 1;
    *width_bits = width;
    return true;
}

// Shape check for a write-only [esp+disp] that may address an active pending
// slot or a caller-cleanup residual slot. Unlike esp_pending_alias_info this
// does not require an absolute entry-ESP depth: the pending/cleanup stacks are
// contiguous from the current ESP, so the offset itself names the slot.
// Entry-stack arguments of a frameless function keep precedence.
bool Lowerer::esp_relative_pending_write_shape(const DecodedInsn& insn,
                                               const Operand& operand,
                                               u8* width_bits) const {
    // POP evaluates its destination EA after the increment: the pre-POP
    // stack depth must not be used to alias an [esp+disp] destination.
    if (insn.op == Op::Pop) return false;
    if (operand.kind != OperandKind::Mem || !operand.write ||
        operand.read) {
        return false;
    }
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    if (width == 64 && find_x87_desc(insn.mnemonic) == nullptr) return false;
    const MemOperand& mem = operand.mem;
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if (mem.disp < 0 || (mem.disp % 4) != 0) return false;
    if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::Frameless) {
        if (find_x87_desc(insn.mnemonic) != nullptr) {
            u32 arg_off = 0;
            u8 arg_width = 32;
            u8 shift_bits = 0;
            if (classify_esp_x87_stack_arg(insn, mem, width, &arg_off,
                                           &arg_width, &shift_bits)) {
                return false;
            }
        } else {
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (classify_esp_stack_arg(insn, mem, width, &stack_off,
                                       &byte_offset)) {
                return false;
            }
        }
    }
    *width_bits = width;
    return true;
}

bool Lowerer::esp_pending_relative_slot(const Operand& operand,
                                        std::size_t* low_index, u8* lanes,
                                        u8* width_bits) const {
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    const MemOperand& mem = operand.mem;
    if (mem.disp < 0 || (mem.disp % 4) != 0) return false;
    const std::size_t off =
        static_cast<std::size_t>(mem.disp / 4);
    if (off >= pending_.size()) return false;
    const std::size_t low = pending_.size() - 1 - off;
    if (pending_[low].width_bits != 32 || pending_[low].value.empty()) {
        return false;
    }
    if (width == 64) {
        if (low == 0) return false;
        if (pending_[low - 1].width_bits != 32 ||
            pending_[low - 1].value.empty()) {
            return false;
        }
    }
    *low_index = low;
    *lanes = width == 64 ? 2 : 1;
    *width_bits = width;
    return true;
}

// Reserve-block alias: a write-only [esp+disp] inside a recognized
// `sub esp, N` out-argument block addresses reserved slot
// `(disp - pushes_since_sub) / 4`. This is a pure block-local stack-relative
// mapping and stays valid even when the function-wide entry-ESP depth is not
// statically known.
bool Lowerer::reserve_pending_slot_info(const DecodedInsn& insn,
                                        const Operand& operand,
                                        std::size_t* owner,
                                        std::int64_t* push_bytes,
                                        std::size_t* low_slot, u8* lanes,
                                        u8* width_bits) const {
    if (operand.kind != OperandKind::Mem || !operand.write ||
        operand.read) {
        return false;
    }
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    if (width == 64 && find_x87_desc(insn.mnemonic) == nullptr) return false;
    const MemOperand& mem = operand.mem;
    if (mem.has_index || mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if ((mem.disp % 4) != 0) return false;
    const auto it = index_by_ea_.find(insn.ea);
    if (it == index_by_ea_.end()) return false;
    const std::size_t index = it->second;
    if (index >= states_.size()) return false;
    const bool is_esp =
        mem.has_base && mem.base.cls == RegClass::Gpr32 &&
        mem.base.index == 4;
    const bool is_alias =
        states_[index].has_reserve_alias && mem.has_base &&
        mem.base.cls == RegClass::Gpr32 &&
        mem.base.index == states_[index].reserve_alias_reg;
    if (!is_esp && !is_alias) return false;
    const std::size_t sub_owner = states_[index].reserve_owner;
    if (sub_owner == kNpos || sub_owner >= states_.size() ||
        states_[sub_owner].reserve_slots == 0) {
        return false;
    }
    const std::size_t slots = states_[sub_owner].reserve_slots;
    const std::int64_t adj = is_alias
        ? states_[index].reserve_alias_push_bytes
        : states_[index].reserve_push_bytes;
    const std::int64_t relative = mem.disp - adj;
    if (relative < 0 ||
        relative >= static_cast<std::int64_t>(slots) * 4) {
        return false;
    }
    if ((relative % 4) != 0) return false;
    const std::size_t q = static_cast<std::size_t>(relative / 4);
    if (width == 64 && q + 1 >= slots) return false;
    *owner = sub_owner;
    // `adj` tracks the base register's offset from `sub esp`; indexing into
    // `pending_` must skip every push emitted after `sub esp` up to `index`.
    *push_bytes = states_[index].reserve_push_bytes;
    *low_slot = q;
    *lanes = width == 64 ? 2 : 1;
    *width_bits = width;
    return true;
}

void Lowerer::esp_alias_pending_ref_indices(
    const DecodedInsn& insn, std::size_t index,
    const std::vector<PendingRef>& pending,
    std::vector<std::size_t>* out) const {
    (void)index;
    const auto find_depth = [&](std::int64_t depth) -> std::size_t {
        for (std::size_t k = 0; k < pending.size(); ++k) {
            const PendingRef& ref = pending[k];
            if (!ref.depth_known || ref.depth != depth) continue;
            if (pending_width(ref) != 32) continue;
            return k;
        }
        return kNpos;
    };
    for (u8 k = 0; k < insn.operand_count; ++k) {
        const Operand& operand = insn.operands[k];
        if (operand.kind != OperandKind::Mem) continue;
        std::int64_t low_depth = 0;
        u8 lanes = 0;
        u8 width = 0;
        if (!esp_pending_alias_info(insn, operand, &low_depth, &lanes,
                                    &width)) {
            continue;
        }
        const std::size_t low = find_depth(low_depth);
        if (low == kNpos) continue;
        if (lanes == 2) {
            const std::size_t high = find_depth(low_depth + 4);
            if (high == kNpos) continue;
            out->push_back(low);
            out->push_back(high);
        } else {
            out->push_back(low);
        }
    }
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
