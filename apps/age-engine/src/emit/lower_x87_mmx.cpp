#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

bool Lowerer::find_x87_stack_arg(u32 relative, u8 access_bits, u32* arg_off,
                                 u8* arg_width, u8* shift_bits,
                                 bool* split64) const {
    if (split64 != nullptr) *split64 = false;
    if (abi_ == nullptr) return false;
    bool found = false;
    u32 best_off = 0;
    u8 best_width = 32;
    u8 best_shift = 0;
    const auto consider = [&](u32 off, u32 width_bits) {
        const u8 effective = width_bits > 32 ? 64 : 32;
        if (relative < off) return;
        const u32 delta = relative - off;
        if (static_cast<u64>(delta) * 8u + access_bits > effective) return;
        if (!found || off > best_off ||
            (off == best_off && effective > best_width)) {
            found = true;
            best_off = off;
            best_width = effective;
            best_shift = static_cast<u8>(delta * 8u);
        }
    };
    if (!abi_->stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            consider(arg.stack_off,
                     arg.width_bits == 0 ? 32u : arg.width_bits);
        }
    } else {
        for (const u32 off : abi_->stack_offsets) {
            consider(off, 32u);
        }
    }
    if (found) {
        *arg_off = best_off;
        *arg_width = best_width;
        *shift_bits = best_shift;
        return true;
    }
    if (split64 != nullptr && access_bits == 64 && (relative % 4u) == 0 &&
        relative <= 0xfffffffbu) {
        const auto has_confirmed_32_slot = [&](u32 off) -> bool {
            bool slot_found = false;
            if (!abi_->stack_params.empty()) {
                for (const abi::BodyStackArg& arg : abi_->stack_params) {
                    if (arg.stack_off == off) {
                        const u32 w =
                            arg.width_bits == 0 ? 32u : arg.width_bits;
                        if (w != 32u || arg.width_unconfirmed) return false;
                        slot_found = true;
                    }
                }
            } else {
                for (const u32 candidate : abi_->stack_offsets) {
                    if (candidate == off) {
                        slot_found = true;
                    }
                }
            }
            return slot_found;
        };
        if (has_confirmed_32_slot(relative) &&
            has_confirmed_32_slot(relative + 4u)) {
            *arg_off = relative;
            *arg_width = 32;
            *shift_bits = 0;
            *split64 = true;
            return true;
        }
    }
    return false;
}

X87MemPlan Lowerer::plan_x87_memory(const DecodedInsn& insn,
                                    const Operand& operand) const {
    X87MemPlan plan;
    const auto fail = [&](Reason reason, const std::string& detail) {
        plan.ok = false;
        plan.reason = reason;
        plan.detail = detail;
        return plan;
    };
    if (operand.kind != OperandKind::Mem) {
        return fail(Reason::FpOrVector, "x87 memory operand");
    }
    const MemOperand& mem = operand.mem;
    if (insn.seg_override != SegOverride::None ||
        mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    if (mem.address_width_bits != 32) {
        return fail(Reason::FormUnsupported, "address width");
    }
    if (mem.has_base &&
        (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8)) {
        return fail(Reason::FormUnsupported, "address base register");
    }
    if (mem.has_index &&
        (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8)) {
        return fail(Reason::FormUnsupported, "address index register");
    }
    const bool base_ebp = mem.has_base && mem.base.index == 5;
    const bool base_esp = mem.has_base && mem.base.index == 4;
    const bool base_ebx =
        fuzzy_sp_aligned() && mem.has_base && mem.base.index == 3;
    const bool index_ebp = mem.has_index && mem.index.index == 5;
    const bool index_esp = mem.has_index && mem.index.index == 4;
    const bool index_ebx =
        fuzzy_sp_aligned() && mem.has_index && mem.index.index == 3;
    const u8 access_bits =
        operand.width_bits == 0 ? 32 : operand.width_bits;
    if (base_esp && !mem.has_index && access_bits <= 64) {
        u32 arg_off = 0;
        u8 arg_width = 32;
        u8 shift_bits = 0;
        if (classify_esp_x87_stack_arg(insn, mem, access_bits, &arg_off,
                                       &arg_width, &shift_bits)) {
            plan.kind = X87MemPlan::Kind::StackParam;
            plan.stack_arg_off = arg_off;
            plan.arg_width = arg_width;
            plan.shift_bits = shift_bits;
            return plan;
        }
    }
    {
        std::size_t owner = kNpos;
        std::int64_t push_bytes = 0;
        std::size_t low_slot = 0;
        u8 reserve_lanes = 0;
        u8 reserve_width = 0;
        if (reserve_pending_slot_info(
                insn, operand, &owner, &push_bytes, &low_slot,
                &reserve_lanes, &reserve_width) &&
            reserve_width == access_bits) {
            if (!emit_active_) {
                plan.kind = X87MemPlan::Kind::PendingSlot;
                plan.arg_width = access_bits;
                return plan;
            }
            const std::size_t after =
                static_cast<std::size_t>(push_bytes / 4);
            const std::size_t needed =
                after + low_slot + (reserve_lanes == 2 ? 2u : 1u);
            if (pending_.size() >= needed) {
                const std::size_t low_index =
                    pending_.size() - 1 - after - low_slot;
                const PendingEntry& low = pending_[low_index];
                const auto is_owner_slot = [&](const PendingEntry& e) {
                    return e.width_bits == 32 && !e.value.empty() &&
                           e.mnemonic == "reserve" &&
                           !e.origins.empty() &&
                           e.origins.front() == owner;
                };
                if (is_owner_slot(low)) {
                    if (reserve_lanes == 1) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.pending_slot_index = low_index;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                    if (low_index > 0 &&
                        is_owner_slot(pending_[low_index - 1])) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.pending_slot_index = low_index;
                        plan.pending_slot_high_index =
                            low_index - 1;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                }
            }
            return fail(Reason::EspRelative,
                        "pending reserve slot mismatch");
        }
    }
    if (base_esp || index_esp) {
        if (base_esp && !mem.has_index && access_bits <= 64) {
            if (access_bits == 32 || access_bits == 64) {
                std::int64_t low_depth = 0;
                u8 lanes = 0;
                u8 width = 0;
                if (esp_pending_alias_info(insn, operand, &low_depth,
                                           &lanes, &width) &&
                    width == access_bits) {
                    const auto find_entry =
                        [&](std::int64_t depth) -> std::size_t {
                        for (std::size_t j = 0; j < pending_.size(); ++j) {
                            const PendingEntry& entry = pending_[j];
                            if (!entry.depth_known ||
                                entry.depth != depth ||
                                entry.width_bits != 32 ||
                                entry.value.empty()) {
                                continue;
                            }
                            return j;
                        }
                        return kNpos;
                    };
                    const std::size_t low = find_entry(low_depth);
                    if (low != kNpos) {
                        if (lanes == 1) {
                            plan.kind = X87MemPlan::Kind::PendingSlot;
                            plan.pending_slot_index = low;
                            plan.arg_width = access_bits;
                            return plan;
                        }
                        const std::size_t high =
                            find_entry(low_depth + 4);
                        if (high != kNpos && high != low) {
                            plan.kind = X87MemPlan::Kind::PendingSlot;
                            plan.pending_slot_index = low;
                            plan.pending_slot_high_index = high;
                            plan.arg_width = access_bits;
                            return plan;
                        }
                    }
                    if (!emit_active_) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                }
            }
            if (access_bits == 32 || access_bits == 64) {
                u8 relative_width = 0;
                if (esp_relative_pending_write_shape(insn, operand,
                                                     &relative_width) &&
                    relative_width == access_bits) {
                    std::size_t low_index = kNpos;
                    u8 relative_lanes = 0;
                    u8 slot_width = 0;
                    if (esp_pending_relative_slot(operand, &low_index,
                                                  &relative_lanes,
                                                  &slot_width) &&
                        slot_width == access_bits) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.pending_slot_index = low_index;
                        if (relative_lanes == 2) {
                            plan.pending_slot_high_index = low_index - 1;
                        }
                        plan.arg_width = access_bits;
                        return plan;
                    }
                    if (!emit_active_) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                }
            }
        }
        if (base_esp && !index_esp && !index_ebp &&
            std_stack_anchors_active() &&
            (!emit_active_ || pending_.empty()) &&
            [&]() {
                u8 shape_width = 0;
                return !esp_relative_pending_write_shape(insn, operand,
                                                         &shape_width);
            }()) {
            const auto idx_it = index_by_ea_.find(insn.ea);
            std::int32_t ndisp = 0;
            if (idx_it != index_by_ea_.end() &&
                std_esp_mem_to_ebp(idx_it->second, mem, &ndisp)) {
                MemOperand nm = mem;
                nm.base = Reg{RegClass::Gpr32, 5};
                nm.disp = ndisp;
                Operand nop = operand;
                nop.mem = nm;
                return plan_x87_memory(insn, nop);
            }
        }
        return fail(Reason::EspRelative, "stack-pointer-relative memory");
    }
    if (base_ebp && mem.has_index) {
        const u8 access_bits =
            operand.width_bits == 0 ? 32u : operand.width_bits;
        if (frame_buffer_mode_ && !index_ebp &&
            is_indexed_frame_form(insn, mem, access_bits, true)) {
            plan.kind = X87MemPlan::Kind::FrameIndexed;
            plan.index_reg = mem.index.index;
            plan.index_disp = static_cast<std::int32_t>(mem.disp);
            plan.index_scale = mem.scale == 0 ? 1u : mem.scale;
            return plan;
        }
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (index_ebp) {
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (index_ebx || (base_ebx && mem.has_index)) {
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (base_ebx) {
        if (!frame_recognized()) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base memory without recognized stack frame");
        }
        if (mem.disp < 8) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot between 0 and 7 is not an argument slot");
        }
        if (mem.disp > std::numeric_limits<std::int32_t>::max()) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        const u8 access_bits =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (access_bits > 64) {
            return fail(Reason::FormUnsupported, "x87 stack argument width");
        }
        const u32 relative = static_cast<u32>(mem.disp - 8);
        u32 arg_off = 0;
        u8 arg_width = 32;
        u8 shift_bits = 0;
        bool split64 = false;
        if (!find_x87_stack_arg(relative, access_bits, &arg_off, &arg_width,
                                &shift_bits, &split64)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        plan.kind = X87MemPlan::Kind::StackParam;
        plan.stack_arg_off = arg_off;
        plan.arg_width = arg_width;
        plan.shift_bits = shift_bits;
        plan.split64 = split64;
        return plan;
    }
    if (base_ebp) {
        if (!frame_recognized()) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base memory without recognized stack frame");
        }
        if (mem.disp < 0) {
            if (mem.disp < std::numeric_limits<std::int32_t>::min()) {
                return fail(Reason::FormUnsupported,
                            "stack displacement out of range");
            }
            plan.kind = X87MemPlan::Kind::FrameLocal;
            plan.frame_offset =
                static_cast<u32>(static_cast<std::int32_t>(mem.disp));
            const u8 access_bits =
                operand.width_bits == 0 ? 32 : operand.width_bits;
            const std::uint64_t d =
                static_cast<std::uint64_t>(-mem.disp);
            if (access_bits == 0 || (access_bits % 8u) != 0 ||
                static_cast<std::uint64_t>(access_bits / 8u) > d) {
                return fail(Reason::FrameSlotUnknown,
                            "x87 frame slot crosses EBP");
            }
            if (frame_buffer_mode_ &&
                !frame_buffer_offset(
                    static_cast<std::int32_t>(mem.disp), access_bits)
                     .has_value()) {
                return fail(Reason::FrameSlotUnknown,
                            "x87 frame buffer slot out of range");
            }
            return plan;
        }
        if (mem.disp < 8) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot between 0 and 7 is not an argument slot");
        }
        if (mem.disp > std::numeric_limits<std::int32_t>::max()) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        const u8 access_bits =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (access_bits > 64) {
            return fail(Reason::FormUnsupported, "x87 stack argument width");
        }
        const u32 relative = static_cast<u32>(mem.disp - 8);
        u32 arg_off = 0;
        u8 arg_width = 32;
        u8 shift_bits = 0;
        bool split64 = false;
        if (!find_x87_stack_arg(relative, access_bits, &arg_off, &arg_width,
                                &shift_bits, &split64)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        plan.kind = X87MemPlan::Kind::StackParam;
        plan.stack_arg_off = arg_off;
        plan.arg_width = arg_width;
        plan.shift_bits = shift_bits;
        plan.split64 = split64;
        return plan;
    }
    plan.kind = X87MemPlan::Kind::General;
    return plan;
}

bool Lowerer::x87_step_valid(const DecodedInsn& insn, const X87Desc& desc,
                             int depth) const {
    if (depth < 0 || depth > 8) return false;
    const std::string& mnemonic = insn.mnemonic;
    // Instructions that reset or rotate the physical x87 stack cannot be
    // represented by a fixed fp0..fp7 slot mapping.
    if (mnemonic == "finit" || mnemonic == "fninit" ||
        mnemonic == "fdecstp" || mnemonic == "fincstp") {
        return false;
    }
    const auto st_indices_ok = [&]() {
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind == OperandKind::Reg &&
                op.reg.cls == RegClass::St &&
                static_cast<int>(op.reg.index) >= depth) {
                return false;
            }
        }
        return true;
    };
    switch (desc.kind) {
        case X87Kind::Load:
            if (depth + 1 > 8) return false;
            return st_indices_ok();
        case X87Kind::Store:
            return depth >= 1 && st_indices_ok();
        case X87Kind::Arith:
            return depth >= 1 && st_indices_ok();
        case X87Kind::Compare:
            if (desc.pop2) return depth >= 2;
            if (insn.operand_count == 0) return false;
            return depth >= 1 && st_indices_ok();
        case X87Kind::Exchange:
            return depth >= 1 && st_indices_ok();
        case X87Kind::ControlLoad:
        case X87Kind::ControlStore:
        case X87Kind::Status:
        case X87Kind::Wait:
        case X87Kind::Control:
            return true;
        case X87Kind::Constant:
            return depth + 1 <= 8;
        case X87Kind::Unary: {
            int need = 1;
            if (mnemonic == "fpatan" || mnemonic == "fyl2x" ||
                mnemonic == "fyl2xp1" || mnemonic == "fscale") {
                need = 2;
            }
            if (depth < need) return false;
            const int delta = x87_stack_delta(mnemonic, desc);
            return depth + delta >= 0 && depth + delta <= 8;
        }
    }
    return false;
}

bool Lowerer::is_noreturn_direct_call(std::size_t index) const {
    if (index >= insns_.size()) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call || insn.branch != BranchKind::Direct ||
        !insn.branch_target) {
        return false;
    }
    const guest_ea target = *insn.branch_target;
    if (const EmitEhTarget* eh = eh_target_for_site(index);
        eh != nullptr && eh->target == EhTarget::AbortTrigger) {
        return true;
    }
    if (is_known_noreturn_address(target)) return true;
    if (in_.index == nullptr) return false;
    const auto& imports = in_.index->imports;
    const auto thunk = std::lower_bound(
        imports.begin(), imports.end(), target,
        [](const EmitImportThunk& entry, guest_ea value) {
            return entry.entry_ea < value;
        });
    if (thunk != imports.end() && thunk->entry_ea == target) {
        const EmitImportContract* contract =
            find_import_contract(thunk->slot_ea);
        return contract != nullptr &&
               is_known_noreturn_symbol(contract->name);
    }
    const auto& abis = in_.index->abis;
    const auto abi_it = std::lower_bound(
        abis.begin(), abis.end(), target,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    return abi_it != abis.end() && abi_it->ea == target &&
           is_known_noreturn_symbol(abi_it->symbol);
}

bool Lowerer::is_noreturn_block_end(std::size_t block) const {
    if (block >= blocks_.size()) return false;
    const Block& b = blocks_[block];
    if (b.end <= b.begin) return false;
    const std::size_t last = b.end - 1;
    return is_noreturn_direct_call(last) && !states_[last].primary_manual &&
           !states_[last].manual_pre;
}

void Lowerer::analyze_x87_heights() {
    x87_has_lowered_ = false;
    x87_uses_sw_ = false;
    x87_declared_depth_ = 0;
    cur_x87_depth_ = -1;
    x87_depth_before_.assign(insns_.size(), -1);
    x87_depth_after_.assign(insns_.size(), -1);
    x87_block_in_.assign(blocks_.size(), -1);
    x87_block_out_.assign(blocks_.size(), -1);
    if (blocks_.empty() || entry_block_ == kNpos) return;

    // Per-block x87 height dataflow. A block whose height is unique at a
    // fixpoint keeps native lowering; a step failure (stack underflow /
    // overflow, invalid x87 form or operand index) or an inconsistent join
    // taints only that block and its successors. Unknown depths (-1) are
    // fail-closed per instruction in lower_x87() / the call gates.
    constexpr int kUnknown = -1;
    constexpr int kUnvisited = -2;
    std::vector<int> in_depth(blocks_.size(), kUnvisited);
    // A block ending in a known-noreturn direct call has no x87 fallthrough
    // edge even though the CFG still lists its fallthrough as a successor.
    std::vector<bool> noreturn_terminal(blocks_.size(), false);
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        const Block& block = blocks_[b];
        if (block.end > block.begin) {
            noreturn_terminal[b] = is_noreturn_direct_call(block.end - 1);
        }
    }
    const auto scan_block = [&](const Block& block, int depth) -> int {
        for (std::size_t i = block.begin; i < block.end; ++i) {
            const DecodedInsn& insn = insns_[i];
            const X87Desc* desc = find_x87_desc(insn.mnemonic);
            int delta = 0;
            if (desc != nullptr) {
                if (!x87_step_valid(insn, *desc, depth)) return kUnknown;
                delta = x87_stack_delta(insn.mnemonic, *desc);
            } else if (insn.op == Op::Call) {
                // A Double-returning call pushes its return value at ST0
                // (the caller's fp height grows by one). A callee with the
                // hidden ST0 input ABI consumes the caller's ST0 first
                // (delta -1; net 0 when it also returns Double).
                const bool pushes =
                    effective_return_kind(call_return_kind(i)) ==
                    abi::ReturnKind::Double;
                const u8 consumes = call_st0_input(i);
                if (consumes != 0 && depth < static_cast<int>(consumes)) {
                    return kUnknown;
                }
                if (pushes && consumes == 0 && depth + 1 > 8) {
                    return kUnknown;
                }
                if (!pushes && consumes == 0) continue;
                delta = (pushes ? 1 : 0) - static_cast<int>(consumes);
            } else {
                continue;
            }
            depth += delta;
            if (depth < 0 || depth > 8) return kUnknown;
        }
        return depth;
    };

    // A manual ABI with hidden ST0 inputs starts with that many live stack
    // slots (called through `double st1, double st0`, bottom-to-top).
    in_depth[entry_block_] =
        abi_ != nullptr ? static_cast<int>(resolution_st0_inputs(*abi_)) : 0;
    std::vector<bool> queued(blocks_.size(), false);
    std::vector<std::size_t> work;
    const auto enqueue = [&](std::size_t b) {
        if (b < blocks_.size() && !queued[b]) {
            queued[b] = true;
            work.push_back(b);
        }
    };
    enqueue(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        queued[b] = false;
        if (in_depth[b] == kUnvisited) continue;
        if (in_depth[b] == kUnknown) {
            if (noreturn_terminal[b]) continue;
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ >= blocks_.size() || in_depth[succ] == kUnknown) {
                    continue;
                }
                in_depth[succ] = kUnknown;
                enqueue(succ);
            }
            continue;
        }
        const int exit_depth = scan_block(blocks_[b], in_depth[b]);
        if (exit_depth == kUnknown) {
            in_depth[b] = kUnknown;
            enqueue(b);
            continue;
        }
        if (noreturn_terminal[b]) continue;
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= blocks_.size()) continue;
            if (in_depth[succ] == kUnvisited) {
                in_depth[succ] = exit_depth;
                enqueue(succ);
            } else if (in_depth[succ] >= 0 &&
                       in_depth[succ] != exit_depth) {
                in_depth[succ] = kUnknown;
                enqueue(succ);
            }
        }
    }
    // Materialize per-block and per-instruction heights only for blocks whose
    // height remains known after the fixpoint; tainted blocks keep -1.
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (in_depth[b] < 0) continue;
        const Block& block = blocks_[b];
        int depth = in_depth[b];
        x87_block_in_[b] = depth;
        for (std::size_t i = block.begin; i < block.end; ++i) {
            const DecodedInsn& insn = insns_[i];
            x87_depth_before_[i] = depth;
            const X87Desc* desc = find_x87_desc(insn.mnemonic);
            int delta = 0;
            if (desc != nullptr) {
                delta = x87_stack_delta(insn.mnemonic, *desc);
            } else if (insn.op == Op::Call) {
                const bool pushes =
                    effective_return_kind(call_return_kind(i)) ==
                    abi::ReturnKind::Double;
                const u8 consumes = call_st0_input(i);
                delta = (pushes ? 1 : 0) -
                        static_cast<int>(consumes);
            }
            depth += delta;
            x87_depth_after_[i] = depth;
        }
        x87_block_out_[b] = depth;
    }
}

X87Action Lowerer::classify_x87(const DecodedInsn& insn,
                                const X87Desc& desc) const {
    X87Action action;
    action.desc = &desc;
    const auto fail = [&](Reason reason, const std::string& detail) {
        action.ok = false;
        action.reason = reason;
        action.detail = detail;
        return action;
    };
    const auto is_st = [](const Operand& operand) {
        return operand.kind == OperandKind::Reg &&
               operand.reg.cls == RegClass::St;
    };
    switch (desc.kind) {
        case X87Kind::Load: {
            if (insn.operand_count != 1) {
                return fail(Reason::FpOrVector, "x87 load operand count");
            }
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Reg) {
                if (desc.integer || !is_st(op)) {
                    return fail(Reason::FpOrVector,
                                "x87 load register form");
                }
                action.kind = X87Action::Kind::StLoad;
                action.st_src = op.reg.index;
                return action;
            }
            if (op.kind != OperandKind::Mem) {
                return fail(Reason::FpOrVector, "x87 load operand");
            }
            action.kind = X87Action::Kind::MemLoad;
            action.width = op.width_bits == 0 ? 32 : op.width_bits;
            if (desc.integer) {
                if (action.width != 16 && action.width != 32 &&
                    action.width != 64) {
                    return fail(Reason::FpOrVector,
                                "x87 integer load width");
                }
            } else if (action.width != 32 && action.width != 64 &&
                       action.width != 80) {
                return fail(Reason::FpOrVector, "x87 load width");
            }
            action.mem = plan_x87_memory(insn, op);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Store: {
            if (insn.operand_count != 1) {
                return fail(Reason::FpOrVector, "x87 store operand count");
            }
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Reg) {
                if (desc.integer || !is_st(op)) {
                    return fail(Reason::FpOrVector,
                                "x87 store register form");
                }
                action.kind = X87Action::Kind::StStore;
                action.st_src = op.reg.index;
                return action;
            }
            if (op.kind != OperandKind::Mem) {
                return fail(Reason::FpOrVector, "x87 store operand");
            }
            action.kind = X87Action::Kind::MemStore;
            action.width = op.width_bits == 0 ? 32 : op.width_bits;
            if (desc.integer) {
                if (action.width != 16 && action.width != 32 &&
                    action.width != 64) {
                    return fail(Reason::FpOrVector,
                                "x87 integer store width");
                }
            } else if (action.width != 32 && action.width != 64 &&
                       action.width != 80) {
                return fail(Reason::FpOrVector, "x87 store width");
            }
            action.mem = plan_x87_memory(insn, op);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Arith: {
            if (!desc.integer && insn.operand_count == 2 &&
                is_st(insn.operands[0]) && is_st(insn.operands[1])) {
                action.kind = X87Action::Kind::StArith;
                action.st_dst = insn.operands[0].reg.index;
                action.st_src = insn.operands[1].reg.index;
                return action;
            }
            if (insn.operand_count != 1 ||
                insn.operands[0].kind != OperandKind::Mem) {
                return fail(Reason::FpOrVector, "x87 arithmetic form");
            }
            if (desc.pop) {
                return fail(Reason::FpOrVector,
                            "x87 arithmetic pop without register form");
            }
            const Operand& op = insn.operands[0];
            action.kind = X87Action::Kind::MemArith;
            action.width = op.width_bits == 0 ? 32 : op.width_bits;
            if (desc.integer) {
                if (action.width != 16 && action.width != 32 &&
                    action.width != 64) {
                    return fail(Reason::FpOrVector,
                                "x87 integer arithmetic width");
                }
            } else if (action.width != 32 && action.width != 64) {
                return fail(Reason::FpOrVector, "x87 arithmetic width");
            }
            action.mem = plan_x87_memory(insn, op);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Compare: {
            if (desc.pop2) {
                if (insn.operand_count != 0) {
                    return fail(Reason::FpOrVector,
                                "x87 compare operand count");
                }
                action.kind = X87Action::Kind::ComparePop2;
                return action;
            }
            if (insn.operand_count == 1 && is_st(insn.operands[0])) {
                action.kind = X87Action::Kind::StCompare;
                action.st_src = insn.operands[0].reg.index;
                return action;
            }
            if (insn.operand_count == 2 && desc.unordered && desc.pop &&
                is_st(insn.operands[0]) && is_st(insn.operands[1])) {
                action.kind = X87Action::Kind::StCompare;
                action.st_src = insn.operands[1].reg.index;
                return action;
            }
            if (insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem && !desc.unordered) {
                const Operand& op = insn.operands[0];
                action.kind = X87Action::Kind::MemCompare;
                action.width = op.width_bits == 0 ? 32 : op.width_bits;
                if (action.width != 32 && action.width != 64) {
                    return fail(Reason::FpOrVector, "x87 compare width");
                }
                action.mem = plan_x87_memory(insn, op);
                if (!action.mem.ok) {
                    action.ok = false;
                    action.reason = action.mem.reason;
                    action.detail = action.mem.detail;
                }
                return action;
            }
            return fail(Reason::FpOrVector, "x87 compare form");
        }
        case X87Kind::Exchange: {
            if (insn.operand_count != 1 || !is_st(insn.operands[0])) {
                return fail(Reason::FpOrVector, "x87 exchange form");
            }
            action.kind = X87Action::Kind::Exchange;
            action.st_src = insn.operands[0].reg.index;
            return action;
        }
        case X87Kind::ControlLoad:
        case X87Kind::ControlStore: {
            if (insn.operand_count != 1 ||
                insn.operands[0].kind != OperandKind::Mem ||
                insn.operands[0].width_bits != 16) {
                return fail(Reason::FpOrVector, "x87 control memory form");
            }
            action.kind = desc.kind == X87Kind::ControlLoad
                              ? X87Action::Kind::ControlLoad
                              : X87Action::Kind::ControlStore;
            action.width = 16;
            action.mem = plan_x87_memory(insn, insn.operands[0]);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Status: {
            if (insn.operand_count != 1) {
                return fail(Reason::FpOrVector, "x87 status operand count");
            }
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Reg) {
                if (op.reg.cls != RegClass::Gpr16 || op.reg.index != 0) {
                    return fail(Reason::FpOrVector,
                                "x87 status destination");
                }
                action.kind = X87Action::Kind::StatusAx;
                return action;
            }
            if (op.kind == OperandKind::Mem && op.width_bits == 16) {
                action.kind = X87Action::Kind::StatusMem;
                action.width = 16;
                action.mem = plan_x87_memory(insn, op);
                if (!action.mem.ok) {
                    action.ok = false;
                    action.reason = action.mem.reason;
                    action.detail = action.mem.detail;
                }
                return action;
            }
            return fail(Reason::FpOrVector, "x87 status form");
        }
        case X87Kind::Wait:
        case X87Kind::Constant:
        case X87Kind::Control:
        case X87Kind::Unary: {
            if (insn.operand_count != 0) {
                return fail(Reason::FpOrVector, "x87 operand count");
            }
            action.kind = X87Action::Kind::Simple;
            return action;
        }
    }
    return fail(Reason::FpOrVector, "x87 unclassified form");
}

std::string Lowerer::x87_stack_read(const X87MemPlan& plan, u8 width) const {
    if (plan.split64 && width == 64) {
        if (packed_args_active_) {
            const auto it_lo = packed_args_slots_.find(plan.stack_arg_off);
            const auto it_hi =
                packed_args_slots_.find(plan.stack_arg_off + 4u);
            if (it_lo != packed_args_slots_.end() ||
                it_hi != packed_args_slots_.end()) {
                if (it_lo != packed_args_slots_.end() &&
                    it_hi != packed_args_slots_.end() &&
                    it_hi->second.offset == it_lo->second.offset + 4u) {
                    return "rt::frame_rd64(packed_args, " +
                           hex_compact(it_lo->second.offset) + ")";
                }
                const std::string lo_expr =
                    it_lo != packed_args_slots_.end()
                        ? "rt::frame_rd32(packed_args, " +
                              hex_compact(it_lo->second.offset) + ")"
                        : ("arg" + std::to_string(plan.stack_arg_off / 4u));
                const std::string hi_expr =
                    it_hi != packed_args_slots_.end()
                        ? "rt::frame_rd32(packed_args, " +
                              hex_compact(it_hi->second.offset) + ")"
                        : ("arg" +
                           std::to_string((plan.stack_arg_off + 4u) / 4u));
                return "((static_cast<std::uint64_t>(" + hi_expr +
                       ") << 32) | static_cast<std::uint64_t>(" + lo_expr +
                       "))";
            }
        }
        if (frame_buffer_mode_) {
            const auto it_lo =
                fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
            const auto it_hi =
                fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off + 4u);
            if (it_lo != fuzzy_sp_arg_buf_off_.end() &&
                it_hi != fuzzy_sp_arg_buf_off_.end() &&
                it_hi->second.offset == it_lo->second.offset + 4u) {
                return "rt::frame_rd64(frame_buf, " +
                       hex_compact(it_lo->second.offset) + ")";
            }
            const std::string lo_expr =
                it_lo != fuzzy_sp_arg_buf_off_.end()
                    ? "rt::frame_rd32(frame_buf, " +
                          hex_compact(it_lo->second.offset) + ")"
                    : ("arg" + std::to_string(plan.stack_arg_off / 4u));
            const std::string hi_expr =
                it_hi != fuzzy_sp_arg_buf_off_.end()
                    ? "rt::frame_rd32(frame_buf, " +
                          hex_compact(it_hi->second.offset) + ")"
                    : ("arg" + std::to_string((plan.stack_arg_off + 4u) / 4u));
            return "((static_cast<std::uint64_t>(" + hi_expr +
                   ") << 32) | static_cast<std::uint64_t>(" + lo_expr + "))";
        }
        const std::string lo =
            "arg" + std::to_string(plan.stack_arg_off / 4u);
        const std::string hi =
            "arg" + std::to_string((plan.stack_arg_off + 4u) / 4u);
        return "((static_cast<std::uint64_t>(" + hi +
               ") << 32) | static_cast<std::uint64_t>(" + lo + "))";
    }
    if (packed_args_active_) {
        const auto it = packed_args_slots_.find(plan.stack_arg_off);
        if (it != packed_args_slots_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_rd" + std::to_string(width) + "(packed_args, " +
                   hex_compact(byte_off) + ")";
        }
    }
    if (frame_buffer_mode_) {
        const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
        if (it != fuzzy_sp_arg_buf_off_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_rd" + std::to_string(width) + "(frame_buf, " +
                   hex_compact(byte_off) + ")";
        }
    }
    const bool arg64 = plan.arg_width > 32;
    const std::string name =
        "arg" + std::to_string(plan.stack_arg_off / 4u);
    if (width == 64) return name;
    std::string expr = name;
    if (plan.shift_bits != 0) {
        expr = "(" + name + " >> " +
               detail::format_u32_literal(static_cast<u32>(plan.shift_bits)) + ")";
    }
    if (!(width == 32 && plan.shift_bits == 0)) {
        expr = "(" + expr + " & " + detail::format_u32_literal(width_mask(width)) + ")";
    }
    if (arg64) {
        expr = "static_cast<std::uint32_t>(" + expr + ")";
    }
    return expr;
}

std::string Lowerer::x87_stack_write(const X87MemPlan& plan, u8 width,
                                     const std::string& value) const {
    if (packed_args_active_) {
        const auto it = packed_args_slots_.find(plan.stack_arg_off);
        if (it != packed_args_slots_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_wr" + std::to_string(width) + "(packed_args, " +
                   hex_compact(byte_off) + ", " + value + ")";
        }
    }
    if (frame_buffer_mode_) {
        const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
        if (it != fuzzy_sp_arg_buf_off_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_wr" + std::to_string(width) + "(frame_buf, " +
                   hex_compact(byte_off) + ", " + value + ")";
        }
    }
    const bool arg64 = plan.arg_width > 32;
    const std::string name =
        "arg" + std::to_string(plan.stack_arg_off / 4u);
    const u32 shift = plan.shift_bits;
    if (width == 64) {
        return name + " = " + value;
    }
    const u64 mask = width == 32 ? 0xFFFFFFFFull
                                  : ((u64{1} << width) - u64{1});
    if (!arg64 && width == 32 && shift == 0) {
        return name + " = " + value;
    }
    if (arg64) {
        const u64 keep = ~(mask << shift);
        std::string rhs;
        if (shift == 0) {
            rhs = "(" + value + " & " +
                  detail::format_u32_literal(static_cast<u32>(mask)) + ")";
        } else {
            rhs = "(static_cast<std::uint64_t>(" + value + " & " +
                  detail::format_u32_literal(static_cast<u32>(mask)) + ") << " +
                  detail::format_u32_literal(shift) + ")";
        }
        return name + " = (" + name + " & " + hex_u64(keep) + ") | " + rhs;
    }
    const u32 keep = ~(static_cast<u32>(mask) << shift);
    std::string rhs;
    if (shift == 0) {
        rhs = "(" + value + " & " + detail::format_u32_literal(static_cast<u32>(mask)) + ")";
    } else {
        rhs = "((" + value + " & " + detail::format_u32_literal(static_cast<u32>(mask)) +
              ") << " + detail::format_u32_literal(shift) + ")";
    }
    return name + " = (" + name + " & " + detail::format_u32_literal(keep) + ") | " + rhs;
}

std::string Lowerer::x87_memory_address(const X87MemPlan& plan,
                                        const MemOperand& mem) const {
    if (plan.kind == X87MemPlan::Kind::FrameIndexed) {
        return "rt::addr32(&frame_buf[" +
               frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                         plan.index_scale, 0) +
               "])";
    }
    if (plan.kind == X87MemPlan::Kind::FrameLocal) {
        if (frame_buffer_mode_) {
            const auto off = frame_buffer_offset(
                static_cast<std::int32_t>(plan.frame_offset), 0);
            if (off.has_value()) {
                return "rt::addr32(&frame_buf[" + hex_compact(*off) + "])";
            }
        }
        return "rt::frame_base() + " + detail::format_u32_literal(plan.frame_offset);
    }
    return read_address(mem);
}

bool Lowerer::lower_x87(std::size_t index, const X87Action& action,
                        std::string& code, Reason* fail_reason,
                        std::string* fail_detail) {
    const DecodedInsn& insn = insns_[index];
    const X87Desc& desc = *action.desc;
    const auto emit = [&](const std::string& statement) {
        code += kIndent + statement + ";\n";
    };
    const auto fail = [&](const std::string& detail) {
        *fail_reason = Reason::FpOrVector;
        *fail_detail = detail;
        return false;
    };
    if (action.mem.kind == X87MemPlan::Kind::FrameLocal) {
        const std::int32_t disp =
            static_cast<std::int32_t>(action.mem.frame_offset);
        const std::uint64_t d =
            static_cast<std::uint64_t>(-static_cast<std::int64_t>(disp));
        const u8 bits = action.width == 0 ? 32 : action.width;
        if (disp >= 0 || bits == 0 || (bits % 8u) != 0 ||
            static_cast<std::uint64_t>(bits / 8u) > d) {
            return fail("x87 frame slot crosses EBP");
        }
        if (frame_buffer_mode_ &&
            !frame_buffer_offset(disp, bits).has_value()) {
            return fail("x87 frame buffer slot out of range");
        }
    }
    if (action.mem.kind == X87MemPlan::Kind::FrameIndexed &&
        !frame_buffer_mode_) {
        return fail("x87 frame indexed access without frame buffer");
    }
    if (action.mem.kind == X87MemPlan::Kind::PendingSlot) {
        if (action.kind != X87Action::Kind::MemStore) {
            return fail("pending stack slot is only valid for x87 store");
        }
        const auto writable = [&](std::size_t slot) {
            return slot < pending_.size() &&
                   pending_[slot].width_bits == 32 &&
                   !pending_[slot].value.empty();
        };
        const u8 bits = action.width == 0 ? 32 : action.width;
        if (bits == 32) {
            if (!writable(action.mem.pending_slot_index)) {
                return fail("pending stack slot is not writable");
            }
        } else if (bits == 64) {
            if (!writable(action.mem.pending_slot_index) ||
                !writable(action.mem.pending_slot_high_index) ||
                action.mem.pending_slot_index ==
                    action.mem.pending_slot_high_index) {
                return fail("pending stack slot pair is not writable");
            }
        } else {
            return fail("pending stack slot x87 width");
        }
    }
    if (index >= x87_depth_before_.size() ||
        x87_depth_before_[index] < 0) {
        return fail("x87 stack height not statically determined");
    }
    const int depth = x87_depth_before_[index];
    if (depth < 0 || depth > 8) {
        return fail("x87 stack height out of range");
    }
    const std::string top_expr =
        depth >= 1 ? "fp" + std::to_string(depth - 1) : std::string();
    const auto at = [&](u8 st_index) -> std::string {
        const int slot = depth - 1 - static_cast<int>(st_index);
        if (slot < 0 || slot >= 8) return std::string();
        return "fp" + std::to_string(slot);
    };
    const auto plus4 = [](const std::string& addr) {
        return "(" + addr + " + 0x00000004u)";
    };
    const auto load_value = [&](const X87MemPlan& plan, u8 width,
                                bool integer,
                                const MemOperand& mem) -> std::string {
        const auto from_u32 = [&](const std::string& src) -> std::string {
            if (integer) {
                if (width == 16) {
                    return "static_cast<double>(static_cast<std::int16_t>(" +
                           src + "))";
                }
                if (width == 32) {
                    return "static_cast<double>(static_cast<std::int32_t>(" +
                           src + "))";
                }
                return "static_cast<double>(static_cast<std::int64_t>(" +
                       src + "))";
            }
            if (width == 32) {
                return "static_cast<double>(std::bit_cast<float>(" + src +
                       "))";
            }
            return "std::bit_cast<double>(static_cast<std::uint64_t>(" + src +
                   "))";
        };
        if (plan.kind == X87MemPlan::Kind::StackParam) {
            if (width == 64) {
                const std::string src = x87_stack_read(plan, 64);
                if (integer) {
                    return "static_cast<double>(static_cast<std::int64_t>(" +
                           src + "))";
                }
                return "std::bit_cast<double>(static_cast<std::uint64_t>(" +
                       src + "))";
            }
            return from_u32(x87_stack_read(plan, width));
        }
        if (plan.kind == X87MemPlan::Kind::FrameIndexed) {
            const std::string src =
                "rt::frame_rd" + std::to_string(width) +
                "(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, width) +
                ")";
            return from_u32(src);
        }
        if (plan.kind == X87MemPlan::Kind::FrameLocal) {
            if (frame_buffer_mode_) {
                const auto off = frame_buffer_offset(
                    static_cast<std::int32_t>(plan.frame_offset), width);
                if (off.has_value()) {
                    const std::string src =
                        "rt::frame_rd" + std::to_string(width) +
                        "(frame_buf, " + hex_compact(*off) + ")";
                    return from_u32(src);
                }
            }
            u32 shift_bits = 0;
            const PromotedLocalSlot* slot = find_promoted_local(
                static_cast<std::int32_t>(plan.frame_offset), width,
                &shift_bits);
            if (slot != nullptr) {
                return from_u32(
                    promoted_local_read(*slot, shift_bits, width));
            }
        }
        const std::string addr = x87_memory_address(plan, mem);
        if (width == 64) {
            const std::string bits =
                "static_cast<std::uint64_t>(rt::rd32(" + addr + ")) | "
                "(static_cast<std::uint64_t>(rt::rd32(" + plus4(addr) +
                ")) << 0x00000020u)";
            if (integer) {
                return "static_cast<double>(static_cast<std::int64_t>(" +
                       bits + "))";
            }
            return "std::bit_cast<double>(" + bits + ")";
        }
        if (integer) {
            if (width == 16) {
                return "static_cast<double>(static_cast<std::int16_t>("
                       "rt::rd16(" + addr + ")))";
            }
            return "static_cast<double>(static_cast<std::int32_t>("
                   "rt::rd32(" + addr + ")))";
        }
        return "static_cast<double>(std::bit_cast<float>(rt::rd32(" + addr +
               ")))";
    };
    const auto float_bits = [](const std::string& value) {
        return "std::bit_cast<std::uint32_t>(static_cast<float>(" + value +
               "))";
    };
    const auto double_bits = [](const std::string& value) {
        return "std::bit_cast<std::uint64_t>(" + value + ")";
    };
    const auto int_bits = [](u8 width, const std::string& value) {
        if (width == 16) {
            return "static_cast<std::uint32_t>(static_cast<std::uint16_t>("
                   "static_cast<std::int16_t>(" + value + ")))";
        }
        if (width == 32) {
            return "static_cast<std::uint32_t>(static_cast<std::int32_t>(" +
                   value + "))";
        }
        return "static_cast<std::uint64_t>(static_cast<std::int64_t>(" +
               value + "))";
    };
    const auto store_mem = [&](const X87MemPlan& plan, u8 width,
                               bool integer, const std::string& value,
                               const MemOperand& mem) {
        const std::string bits =
            integer ? int_bits(width, value)
                    : (width == 32 ? float_bits(value) : double_bits(value));
        if (plan.kind == X87MemPlan::Kind::PendingSlot) {
            const auto emit_slot_write = [&](std::size_t idx,
                                             const std::string& rhs) {
                if (pending_[idx].is_addr_slot) {
                    emit("rt::wr32(" + pending_[idx].value + ", " + rhs + ")");
                } else {
                    emit(pending_[idx].value + " = " + rhs);
                }
            };
            if (width == 32) {
                emit_slot_write(plan.pending_slot_index, bits);
            } else if (width == 64) {
                const std::string tmp = new_temp();
                emit("std::uint64_t " + tmp +
                     " = static_cast<std::uint64_t>(" + bits + ")");
                emit_slot_write(plan.pending_slot_index,
                                "static_cast<std::uint32_t>(" + tmp + ")");
                emit_slot_write(plan.pending_slot_high_index,
                                "static_cast<std::uint32_t>(" + tmp +
                                " >> 0x00000020u)");
            }
            return;
        }
        if (plan.kind == X87MemPlan::Kind::FrameIndexed) {
            const std::string dest =
                "rt::frame_wr" + std::to_string(width) +
                "(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, width) +
                ", ";
            if (width == 64) {
                emit(dest + "static_cast<std::uint64_t>(" + bits + "))");
            } else if (width == 16) {
                emit(dest + "static_cast<std::uint16_t>(" + bits + "))");
            } else {
                emit(dest + bits + ")");
            }
            return;
        }
        if (plan.kind == X87MemPlan::Kind::FrameLocal) {
            if (frame_buffer_mode_) {
                const auto off = frame_buffer_offset(
                    static_cast<std::int32_t>(plan.frame_offset), width);
                if (off.has_value()) {
                    const std::string dest =
                        "rt::frame_wr" + std::to_string(width) +
                        "(frame_buf, " + hex_compact(*off) + ", ";
                    if (width == 64) {
                        emit(dest + "static_cast<std::uint64_t>(" + bits +
                             "))");
                    } else if (width == 16) {
                        emit(dest + "static_cast<std::uint16_t>(" + bits +
                             "))");
                    } else {
                        emit(dest + bits + ")");
                    }
                    return;
                }
            }
            u32 shift_bits = 0;
            const PromotedLocalSlot* slot = find_promoted_local(
                static_cast<std::int32_t>(plan.frame_offset), width,
                &shift_bits);
            if (slot != nullptr) {
                emit(promoted_local_write(*slot, shift_bits, width, bits));
                return;
            }
        }
        if (plan.kind == X87MemPlan::Kind::StackParam) {
            if (plan.split64 && width == 64) {
                const std::string tmp = new_temp();
                emit("const std::uint64_t " + tmp +
                     " = static_cast<std::uint64_t>(" + bits + ")");
                if (packed_args_active_) {
                    const auto it_lo =
                        packed_args_slots_.find(plan.stack_arg_off);
                    const auto it_hi =
                        packed_args_slots_.find(plan.stack_arg_off + 4u);
                    if (it_lo != packed_args_slots_.end() ||
                        it_hi != packed_args_slots_.end()) {
                        if (it_lo != packed_args_slots_.end() &&
                            it_hi != packed_args_slots_.end() &&
                            it_hi->second.offset ==
                                it_lo->second.offset + 4u) {
                            emit("rt::frame_wr64(packed_args, " +
                                 hex_compact(it_lo->second.offset) + ", " +
                                 tmp + ")");
                            return;
                        }
                        const std::string lo_val =
                            "static_cast<std::uint32_t>(" + tmp + ")";
                        const std::string hi_val =
                            "static_cast<std::uint32_t>(" + tmp +
                            " >> 0x00000020u)";
                        if (it_lo != packed_args_slots_.end()) {
                            emit("rt::frame_wr32(packed_args, " +
                                 hex_compact(it_lo->second.offset) + ", " +
                                 lo_val + ")");
                        } else {
                            emit("arg" +
                                 std::to_string(plan.stack_arg_off / 4u) +
                                 " = " + lo_val);
                        }
                        if (it_hi != packed_args_slots_.end()) {
                            emit("rt::frame_wr32(packed_args, " +
                                 hex_compact(it_hi->second.offset) + ", " +
                                 hi_val + ")");
                        } else {
                            emit("arg" +
                                 std::to_string((plan.stack_arg_off + 4u) /
                                                4u) +
                                 " = " + hi_val);
                        }
                        return;
                    }
                }
                if (frame_buffer_mode_) {
                    const auto it_lo =
                        fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
                    const auto it_hi =
                        fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off + 4u);
                    if (it_lo != fuzzy_sp_arg_buf_off_.end() &&
                        it_hi != fuzzy_sp_arg_buf_off_.end() &&
                        it_hi->second.offset == it_lo->second.offset + 4u) {
                        emit("rt::frame_wr64(frame_buf, " +
                             hex_compact(it_lo->second.offset) + ", " + tmp +
                             ")");
                        return;
                    }
                    const std::string lo_val =
                        "static_cast<std::uint32_t>(" + tmp + ")";
                    const std::string hi_val =
                        "static_cast<std::uint32_t>(" + tmp +
                        " >> 0x00000020u)";
                    if (it_lo != fuzzy_sp_arg_buf_off_.end()) {
                        emit("rt::frame_wr32(frame_buf, " +
                             hex_compact(it_lo->second.offset) + ", " +
                             lo_val + ")");
                    } else {
                        emit("arg" + std::to_string(plan.stack_arg_off / 4u) +
                             " = " + lo_val);
                    }
                    if (it_hi != fuzzy_sp_arg_buf_off_.end()) {
                        emit("rt::frame_wr32(frame_buf, " +
                             hex_compact(it_hi->second.offset) + ", " +
                             hi_val + ")");
                    } else {
                        emit("arg" +
                             std::to_string((plan.stack_arg_off + 4u) / 4u) +
                             " = " + hi_val);
                    }
                    return;
                }
                emit("arg" + std::to_string(plan.stack_arg_off / 4u) +
                     " = static_cast<std::uint32_t>(" + tmp + ")");
                emit("arg" + std::to_string((plan.stack_arg_off + 4u) / 4u) +
                     " = static_cast<std::uint32_t>(" + tmp +
                     " >> 0x00000020u)");
                return;
            }
            emit(x87_stack_write(plan, width, bits));
            return;
        }
        const std::string addr = x87_memory_address(plan, mem);
        if (width == 16) {
            emit("rt::wr16(" + addr + ", " + bits + ")");
            return;
        }
        if (width == 32) {
            emit("rt::wr32(" + addr + ", " + bits + ")");
            return;
        }
        emit("rt::wr32(" + addr +
             ", static_cast<std::uint32_t>(" + bits + "))");
        emit("rt::wr32(" + plus4(addr) +
             ", static_cast<std::uint32_t>((" + bits +
             ") >> 0x00000020u))");
    };
    const auto arith_expr = [](const std::string& helper,
                               const std::string& lhs,
                               const std::string& rhs) -> std::string {
        if (helper == "add") return "(" + lhs + " + " + rhs + ")";
        if (helper == "multiply") return "(" + lhs + " * " + rhs + ")";
        if (helper == "subtract") return "(" + lhs + " - " + rhs + ")";
        if (helper == "subtract_reversed") {
            return "(" + rhs + " - " + lhs + ")";
        }
        if (helper == "divide") return "(" + lhs + " / " + rhs + ")";
        return "(" + rhs + " / " + lhs + ")";
    };
    const auto emit_compare = [&](const std::string& rhs) {
        const std::string& top = top_expr;
        const std::string sw =
            "static_cast<std::uint16_t>((fp_sw & 0xbaffu) | "
            "((std::isnan(" +
            top + ") || std::isnan(" + rhs + ")) ? 0x4500u : ((" + top +
            " < " + rhs + ") ? 0x0100u : ((" + top + " > " + rhs +
            ") ? 0x0000u : 0x4000u))))";
        emit("fp_sw = " + sw);
    };
    switch (action.kind) {
        case X87Action::Kind::StLoad: {
            const std::string src = at(action.st_src);
            if (src.empty()) return fail("x87 stack operand out of range");
            emit("fp" + std::to_string(depth) + " = " + src);
            return true;
        }
        case X87Action::Kind::MemLoad: {
            if (action.width != 32 && action.width != 64 &&
                !(desc.integer &&
                  (action.width == 16 || action.width == 64))) {
                return fail("x87 load width has no native lowering");
            }
            emit("fp" + std::to_string(depth) + " = " +
                 load_value(action.mem, action.width, desc.integer,
                            insn.operands[0].mem));
            return true;
        }
        case X87Action::Kind::StStore: {
            const std::string dst = at(action.st_src);
            if (dst.empty() || top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit(dst + " = " + top_expr);
            return true;
        }
        case X87Action::Kind::MemStore: {
            if (action.width != 32 && action.width != 64 &&
                !(desc.integer &&
                  (action.width == 16 || action.width == 64))) {
                return fail("x87 store width has no native lowering");
            }
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            store_mem(action.mem, action.width, desc.integer, top_expr,
                      insn.operands[0].mem);
            return true;
        }
        case X87Action::Kind::StArith: {
            const std::string lhs = at(action.st_dst);
            const std::string rhs = at(action.st_src);
            if (lhs.empty() || rhs.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit(lhs + " = " + arith_expr(desc.helper, lhs, rhs));
            return true;
        }
        case X87Action::Kind::MemArith: {
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            const std::string rhs =
                load_value(action.mem, action.width, desc.integer,
                           insn.operands[0].mem);
            emit(top_expr + " = " +
                 arith_expr(desc.helper, top_expr, rhs));
            return true;
        }
        case X87Action::Kind::StCompare: {
            const std::string rhs = at(action.st_src);
            if (rhs.empty() || top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit_compare(rhs);
            return true;
        }
        case X87Action::Kind::MemCompare: {
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            const std::string rhs_name = new_temp();
            emit("const double " + rhs_name + " = " +
                 load_value(action.mem, action.width, false,
                            insn.operands[0].mem));
            emit_compare(rhs_name);
            return true;
        }
        case X87Action::Kind::ComparePop2: {
            if (depth < 2) return fail("x87 stack operand out of range");
            const std::string rhs = at(1);
            emit_compare(rhs);
            return true;
        }
        case X87Action::Kind::Exchange: {
            const std::string other = at(action.st_src);
            if (other.empty() || top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit("std::swap(" + top_expr + ", " + other + ")");
            return true;
        }
        case X87Action::Kind::ControlLoad:
            // fldcw is structurally ignored: the emitter keeps no runtime
            // x87 control-word state.
            return true;
        case X87Action::Kind::ControlStore: {
            const std::string kDefaultControl = "0x0000027fu";
            if (action.mem.kind == X87MemPlan::Kind::FrameIndexed) {
                if (!frame_buffer_mode_) {
                    return fail("x87 control word frame indexed out of range");
                }
                emit("rt::frame_wr16(frame_buf, " +
                     frame_indexed_offset_expr(action.mem.index_reg,
                                               action.mem.index_disp,
                                               action.mem.index_scale, 16) +
                     ", " + kDefaultControl + ")");
                return true;
            }
            if (action.mem.kind == X87MemPlan::Kind::FrameLocal) {
                if (frame_buffer_mode_) {
                    const auto off = frame_buffer_offset(
                        static_cast<std::int32_t>(
                            action.mem.frame_offset),
                        16);
                    if (!off.has_value()) {
                        return fail("x87 control word frame slot out of range");
                    }
                    emit("rt::frame_wr16(frame_buf, " + hex_compact(*off) +
                         ", " + kDefaultControl + ")");
                    return true;
                }
                u32 shift_bits = 0;
                const PromotedLocalSlot* slot = find_promoted_local(
                    static_cast<std::int32_t>(action.mem.frame_offset), 16,
                    &shift_bits);
                if (slot != nullptr) {
                    emit(promoted_local_write(*slot, shift_bits, 16,
                                              kDefaultControl));
                    return true;
                }
            }
            if (action.mem.kind == X87MemPlan::Kind::StackParam) {
                emit(x87_stack_write(action.mem, 16, kDefaultControl));
            } else {
                emit("rt::wr16(" +
                     x87_memory_address(action.mem,
                                        insn.operands[0].mem) +
                     ", " + kDefaultControl + ")");
            }
            return true;
        }
        case X87Action::Kind::StatusAx:
            emit("eax = (eax & 0xffff0000u) | "
                 "static_cast<std::uint32_t>(fp_sw)");
            return true;
        case X87Action::Kind::StatusMem:
            if (action.mem.kind == X87MemPlan::Kind::FrameIndexed) {
                if (!frame_buffer_mode_) {
                    return fail("x87 status word frame indexed out of range");
                }
                emit("rt::frame_wr16(frame_buf, " +
                     frame_indexed_offset_expr(action.mem.index_reg,
                                               action.mem.index_disp,
                                               action.mem.index_scale, 16) +
                     ", static_cast<std::uint32_t>(fp_sw))");
                return true;
            }
            if (action.mem.kind == X87MemPlan::Kind::FrameLocal) {
                if (frame_buffer_mode_) {
                    const auto off = frame_buffer_offset(
                        static_cast<std::int32_t>(
                            action.mem.frame_offset),
                        16);
                    if (!off.has_value()) {
                        return fail("x87 status word frame slot out of range");
                    }
                    emit("rt::frame_wr16(frame_buf, " + hex_compact(*off) +
                         ", static_cast<std::uint32_t>(fp_sw))");
                    return true;
                }
                u32 shift_bits = 0;
                const PromotedLocalSlot* slot = find_promoted_local(
                    static_cast<std::int32_t>(action.mem.frame_offset), 16,
                    &shift_bits);
                if (slot != nullptr) {
                    emit(promoted_local_write(
                        *slot, shift_bits, 16,
                        "static_cast<std::uint32_t>(fp_sw)"));
                    return true;
                }
            }
            if (action.mem.kind == X87MemPlan::Kind::StackParam) {
                emit(x87_stack_write(action.mem, 16,
                                     "static_cast<std::uint32_t>(fp_sw)"));
            } else {
                emit("rt::wr16(" +
                     x87_memory_address(action.mem,
                                        insn.operands[0].mem) +
                     ", static_cast<std::uint32_t>(fp_sw))");
            }
            return true;
        case X87Action::Kind::Simple: {
            const std::string& mnemonic = insn.mnemonic;
            if (mnemonic == "fwait" || mnemonic == "wait") return true;
            if (mnemonic == "fnclex" || mnemonic == "fclex" ||
                mnemonic == "fnop") {
                return true;
            }
            if (mnemonic == "fldz") {
                emit("fp" + std::to_string(depth) + " = 0.0");
                return true;
            }
            if (mnemonic == "fld1") {
                emit("fp" + std::to_string(depth) + " = 1.0");
                return true;
            }
            if (mnemonic == "fldpi") {
                emit("fp" + std::to_string(depth) +
                     " = 3.14159265358979323846");
                return true;
            }
            if (mnemonic == "fldl2e") {
                emit("fp" + std::to_string(depth) +
                     " = 1.44269504088896340736");
                return true;
            }
            if (mnemonic == "fldlg2") {
                emit("fp" + std::to_string(depth) +
                     " = 0.30102999566398119521");
                return true;
            }
            if (mnemonic == "fldln2") {
                emit("fp" + std::to_string(depth) +
                     " = 0.69314718055994530942");
                return true;
            }
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            if (mnemonic == "fchs") {
                emit(top_expr + " = -" + top_expr);
                return true;
            }
            if (mnemonic == "ftst") {
                emit_compare("0.0");
                return true;
            }
            if (mnemonic == "fxam") {
                emit(
                    "fp_sw = static_cast<std::uint16_t>((fp_sw & 0xb8ffu) | "
                    "(std::signbit(" +
                    top_expr + ") ? 0x0200u : 0u) | (std::isnan(" + top_expr +
                    ") ? 0x0100u : (std::isinf(" + top_expr +
                    ") ? 0x0500u : ((" + top_expr +
                    " == 0.0) ? 0x4000u : ((std::fpclassify(" + top_expr +
                    ") == FP_SUBNORMAL) ? 0x4400u : 0x0400u)))))");
                return true;
            }
            if (mnemonic == "fabs") {
                emit(top_expr + " = std::fabs(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "fsqrt") {
                emit(top_expr + " = std::sqrt(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "fsin") {
                emit(top_expr + " = std::sin(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "fcos") {
                emit(top_expr + " = std::cos(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "frndint") {
                emit(top_expr + " = std::nearbyint(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "f2xm1") {
                emit(top_expr + " = (std::exp2(" + top_expr + ") - 1.0)");
                return true;
            }
            if (mnemonic == "fscale" || mnemonic == "fyl2x" ||
                mnemonic == "fpatan") {
                if (depth < 2) {
                    return fail("x87 stack operand out of range");
                }
                const std::string st1 = at(1);
                if (st1.empty()) return fail("x87 stack operand out of range");
                if (mnemonic == "fscale") {
                    emit(top_expr + " = (" + top_expr +
                         " * std::exp2(std::trunc(" + st1 + ")))");
                } else if (mnemonic == "fyl2x") {
                    emit(st1 + " = (" + st1 + " * std::log2(" + top_expr +
                         "))");
                } else {
                    emit(st1 + " = std::atan2(" + st1 + ", " + top_expr +
                         ")");
                }
                return true;
            }
            return fail("x87 instruction has no native lowering");
        }
    }
    return fail("x87 unhandled form");
}

std::string Lowerer::read_mmx64(const DecodedInsn& insn,
                                const Operand& operand) const {
    if (operand.kind == OperandKind::Reg &&
        operand.reg.cls == RegClass::Mm) {
        return "mm" + std::to_string(static_cast<unsigned>(operand.reg.index));
    }
    if (operand.kind != OperandKind::Mem) return std::string();
    const MemPlan plan = plan_memory(insn, operand, false);
    if (!plan.ok) return std::string();
    const auto combine = [](const std::string& low, const std::string& high) {
        return "(static_cast<std::uint64_t>(" + low +
               ") | (static_cast<std::uint64_t>(" + high +
               ") << 32))";
    };
    if (plan.kind == MemPlan::Kind::General) {
        const std::string address = read_address(operand.mem);
        return combine("rt::rd32(" + address + ")",
                       "rt::rd32((" + address + ") + 4u)");
    }
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) return std::string();
        const std::string address = read_address(operand.mem);
        return combine("rt::" + std::string(seg) + "_read32(" + address + ")",
                       "rt::" + std::string(seg) + "_read32((" + address +
                           ") + 4u)");
    }
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) return std::string();
        return "rt::frame_rd64(frame_buf, " +
               frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                         plan.index_scale, 64) +
               ")";
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        if (frame_buffer_mode_) {
            const auto off = frame_buffer_offset(
                static_cast<std::int32_t>(plan.frame_offset), 64);
            if (!off.has_value()) return std::string();
            return "rt::frame_rd64(frame_buf, " + hex_compact(*off) + ")";
        }
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), 64, &shift_bits);
        if (slot != nullptr) {
            return promoted_local_read(*slot, shift_bits, 64);
        }
        const std::string address =
            "rt::frame_base() + " + detail::format_u32_literal(plan.frame_offset);
        return combine("rt::rd32(" + address + ")",
                       "rt::rd32((" + address + ") + 4u)");
    }
    return std::string();
}

bool Lowerer::write_mmx64(const Operand& dst,
                          const std::string& value_expr,
                          const DecodedInsn& insn, std::string& code,
                          Reason* fail_reason,
                          std::string* fail_detail) const {
    const MemPlan plan = plan_memory(insn, dst, false);
    if (!plan.ok) {
        *fail_reason = plan.reason;
        *fail_detail = plan.detail;
        return false;
    }
    const auto fail = [&](Reason reason, const std::string& detail) {
        *fail_reason = reason;
        *fail_detail = detail;
        return false;
    };
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) {
            return fail(Reason::SegmentOverride,
                        "segment helper unavailable");
        }
        const std::string address = read_address(dst.mem);
        code += kIndent + "rt::" + std::string(seg) + "_write32(" + address +
                ", static_cast<std::uint32_t>(" + value_expr + "));\n";
        code += kIndent + "rt::" + std::string(seg) + "_write32((" + address +
                ") + 4u, static_cast<std::uint32_t>((" + value_expr +
                ") >> 32));\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) {
            return fail(Reason::FrameSlotUnknown,
                        "frame indexed access without frame buffer");
        }
        code += kIndent + "rt::frame_wr64(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, 64) +
                ", static_cast<std::uint64_t>(" + value_expr + "));\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal && frame_buffer_mode_) {
        const auto off = frame_buffer_offset(
            static_cast<std::int32_t>(plan.frame_offset), 64);
        if (!off.has_value()) {
            return fail(Reason::FrameSlotUnknown,
                        "frame buffer slot out of range");
        }
        code += kIndent + "rt::frame_wr64(frame_buf, " + hex_compact(*off) +
                ", static_cast<std::uint64_t>(" + value_expr + "));\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), 64, &shift_bits);
        if (slot != nullptr) {
            code += kIndent +
                    promoted_local_write(*slot, shift_bits, 64, value_expr) +
                    ";\n";
            return true;
        }
    }
    if (plan.kind == MemPlan::Kind::StackParam) {
        return fail(Reason::FormUnsupported, "mmx stack argument width");
    }
    std::string address;
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        address = "rt::frame_base() + " + detail::format_u32_literal(plan.frame_offset);
    } else {
        address = read_address(dst.mem);
    }
    code += kIndent + "rt::wr32(" + address +
            ", static_cast<std::uint32_t>(" + value_expr + "));\n";
    code += kIndent + "rt::wr32((" + address +
            ") + 4u, static_cast<std::uint32_t>((" + value_expr +
            ") >> 32));\n";
    return true;
}

bool Lowerer::lower_mmx(std::size_t index, const DecodedInsn& insn,
                        MmxKind kind, std::string& code,
                        Reason* fail_reason, std::string* fail_detail) {
    (void)index;
    const auto fail = [&](Reason reason, const std::string& detail) {
        *fail_reason = reason;
        *fail_detail = detail;
        return false;
    };
    // EMMS only clears the MMX/x87 state; the generated C++ has no tag word.
    if (kind == MmxKind::Emms) return true;
    const auto mm_name = [](u8 index_value) {
        return "mm" +
               std::to_string(static_cast<unsigned>(index_value));
    };
    const auto is_mm = [](const Operand& operand) {
        return operand.kind == OperandKind::Reg &&
               operand.reg.cls == RegClass::Mm;
    };
    if (kind == MmxKind::Movq || kind == MmxKind::Movd) {
        const bool wide = kind == MmxKind::Movq;
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (is_mm(dst)) {
            std::string rhs;
            if (is_mm(src)) {
                rhs = mm_name(src.reg.index);
                if (!wide) {
                    rhs = "static_cast<std::uint64_t>(static_cast<"
                          "std::uint32_t>(" + rhs + "))";
                }
            } else if (src.kind == OperandKind::Reg) {
                const ReadResult value = read_reg(src.reg);
                if (!value.ok) return fail(value.reason, value.detail);
                rhs = "static_cast<std::uint64_t>(" + value.expr + ")";
            } else if (src.kind == OperandKind::Mem) {
                if (wide) {
                    rhs = read_mmx64(insn, src);
                    if (rhs.empty()) {
                        return fail(Reason::FormUnsupported,
                                    "mmx memory source");
                    }
                } else {
                    const ReadResult value =
                        read_operand(src, insn, false);
                    if (!value.ok) return fail(value.reason, value.detail);
                    rhs = "static_cast<std::uint64_t>(" + value.expr + ")";
                }
            } else {
                return fail(Reason::FormUnsupported, "mmx load source");
            }
            code += kIndent + mm_name(dst.reg.index) + " = " + rhs + ";\n";
            return true;
        }
        if (!is_mm(src)) {
            return fail(Reason::FormUnsupported, "mmx store source");
        }
        const std::string value = mm_name(src.reg.index);
        if (dst.kind == OperandKind::Reg) {
            if (wide) {
                return fail(Reason::FormUnsupported, "movq destination");
            }
            return assign_gpr(dst.reg,
                              "static_cast<std::uint32_t>(" + value + ")",
                              code, fail_reason, fail_detail);
        }
        if (dst.kind == OperandKind::Mem) {
            if (wide) {
                return write_mmx64(dst, value, insn, code, fail_reason,
                                   fail_detail);
            }
            return write_memory(
                dst, "static_cast<std::uint32_t>(" + value + ")", insn,
                code, fail_reason, fail_detail);
        }
        return fail(Reason::FormUnsupported, "mmx store destination");
    }

    if (insn.operand_count != 2 || !is_mm(insn.operands[0])) {
        return fail(Reason::FormUnsupported, "mmx packed destination");
    }
    const std::string lhs = mm_name(insn.operands[0].reg.index);
    const Operand& src = insn.operands[1];
    std::string rhs;
    if (is_mm(src)) {
        rhs = mm_name(src.reg.index);
    } else if (src.kind == OperandKind::Mem) {
        rhs = read_mmx64(insn, src);
        if (rhs.empty()) {
            return fail(Reason::FormUnsupported, "mmx memory source");
        }
    } else if (src.kind == OperandKind::Imm) {
        rhs = hex_u64(src.imm);
    } else {
        return fail(Reason::FormUnsupported, "mmx packed source");
    }
    code += kIndent + lhs + " = rt::mmx_" + insn.mnemonic + "(" + lhs +
            ", " + rhs + ");\n";
    return true;
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
