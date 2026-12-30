#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

PendingEntry Lowerer::pending_from_index(std::size_t push_index) const {
    PendingEntry entry;
    entry.push_index = push_index;
    const DecodedInsn& insn = insns_[push_index];
    entry.push_ea = insn.ea;
    entry.length = insn.length;
    // Pushed width is the operand width (a 66-prefixed push pushes 16 bits);
    // Zydis stack_width is the stack-pointer width, not the operand width.
    entry.width_bits = insn.operand_count != 0
                           ? insn.operands[0].width_bits
                           : insn.stack_width_bits;
    if (push_index < insn_push_temp_.size() &&
        insn_push_temp_[push_index] != kNpos) {
        entry.value = "p" + std::to_string(insn_push_temp_[push_index]);
    }
    entry.mnemonic = insn.mnemonic;
    entry.op_class = instruction_class(insn);
    entry.form = instruction_form(insn);
    entry.origins = {push_index};
    entry.save_like = push_is_save_like(push_index);
    if (entry.width_bits == 32 && push_index < esp_delta_known_.size() &&
        esp_delta_known_[push_index]) {
        entry.depth_known = true;
        entry.depth = esp_delta_before_[push_index] - 4;
    }
    return entry;
}

PendingRef Lowerer::pending_ref_from_push(std::size_t push_index) const {
    PendingRef ref;
    ref.kind = PendingRef::Kind::Push;
    ref.push_index = push_index;
    ref.width_bits = push_width_at(push_index);
    ref.origins = {push_index};
    ref.save_like = push_is_save_like(push_index);
    if (ref.width_bits == 32 && push_index < esp_delta_known_.size() &&
        esp_delta_known_[push_index]) {
        ref.depth_known = true;
        ref.depth = esp_delta_before_[push_index] - 4;
    }
    return ref;
}

std::string Lowerer::reserve_slot_name(guest_ea reserve_ea,
                                       std::size_t slot) const {
    return "pr_" + detail::format_ea_bare(static_cast<u32>(reserve_ea)) + "_" +
           std::to_string(slot);
}

std::string Lowerer::reuse_slot_name(guest_ea write_ea,
                                     std::size_t lane) const {
    return "prw_" + detail::format_ea_bare(static_cast<u32>(write_ea)) + "_" +
           std::to_string(lane);
}

PendingRef Lowerer::pending_ref_from_reuse(std::size_t write_index,
                                            std::size_t lane) const {
    PendingRef ref;
    ref.kind = PendingRef::Kind::Reuse;
    ref.reuse_index = write_index;
    ref.reuse_lane = static_cast<u8>(lane);
    ref.width_bits = 32;
    ref.origins = {write_index};
    return ref;
}

PendingRef Lowerer::pending_ref_from_reserve(std::size_t reserve_index,
                                             std::size_t slot) const {
    PendingRef ref;
    ref.kind = PendingRef::Kind::Reserve;
    ref.reserve_index = reserve_index;
    ref.slot = slot;
    ref.width_bits = 32;
    ref.origins = {reserve_index};
    if (reserve_index < states_.size() &&
        states_[reserve_index].reserve_slots != 0 &&
        reserve_index < esp_delta_known_.size() &&
        esp_delta_known_[reserve_index]) {
        const std::int64_t bytes = static_cast<std::int64_t>(
            states_[reserve_index].reserve_slots) * 4;
        ref.depth_known = true;
        ref.depth = esp_delta_before_[reserve_index] - bytes +
                    static_cast<std::int64_t>(slot) * 4;
    }
    return ref;
}

void Lowerer::append_reserve_refs(std::vector<PendingRef>& pending,
                                  std::size_t reserve_index) const {
    if (reserve_index >= states_.size()) return;
    const std::size_t slots = states_[reserve_index].reserve_slots;
    for (std::size_t q = slots; q-- > 0;) {
        pending.push_back(pending_ref_from_reserve(reserve_index, q));
    }
}

void Lowerer::append_esp_slot_refs(std::vector<PendingRef>& pending,
                                   std::size_t alloc_index) const {
    if (alloc_index >= esp_slot_allocs_.size()) return;
    const EspSlotAlloc& alloc = esp_slot_allocs_[alloc_index];
    const std::size_t words = alloc.bytes / 4;
    for (std::size_t q = words; q-- > 0;) {
        PendingRef ref;
        ref.kind = PendingRef::Kind::EspSlot;
        ref.esp_alloc_index = alloc_index;
        ref.slot = q;
        ref.width_bits = 32;
        ref.is_addr_slot = true;
        if (alloc.sub_index < insns_.size()) {
            ref.origins = {alloc.sub_index};
        }
        pending.push_back(std::move(ref));
    }
}

void Lowerer::materialize_esp_slots(std::size_t alloc_index) {
    if (alloc_index >= esp_slot_allocs_.size()) return;
    std::vector<PendingRef> refs;
    append_esp_slot_refs(refs, alloc_index);
    for (const PendingRef& ref : refs) {
        pending_.push_back(pending_from_ref(ref));
    }
}

void Lowerer::materialize_reserve_slots(std::size_t sub_index,
                                        std::string& code) {
    if (sub_index >= states_.size() || sub_index >= insns_.size()) return;
    const std::size_t slots = states_[sub_index].reserve_slots;
    if (slots == 0) return;
    const guest_ea ea = insns_[sub_index].ea;
    for (std::size_t q = 0; q < slots; ++q) {
        code += kIndent + "std::uint32_t " +
                reserve_slot_name(ea, q) + " = 0;\n";
    }
    for (std::size_t q = slots; q-- > 0;) {
        pending_.push_back(
            pending_from_ref(pending_ref_from_reserve(sub_index, q)));
    }
}

std::string Lowerer::pending_phi_name(guest_ea block_start,
                                      std::size_t slot) const {
    return "pj_" + detail::format_ea_bare(static_cast<u32>(block_start)) + "_" +
           std::to_string(slot);
}

PendingEntry Lowerer::pending_from_ref(const PendingRef& ref) const {
    if (ref.kind == PendingRef::Kind::Push) {
        return pending_from_index(ref.push_index);
    }
    if (ref.kind == PendingRef::Kind::Reuse) {
        PendingEntry entry;
        entry.push_index = kNpos;
        if (ref.reuse_index < insns_.size()) {
            const DecodedInsn& write = insns_[ref.reuse_index];
            entry.push_ea = write.ea;
            entry.length = write.length;
        }
        entry.width_bits = 32;
        entry.value = reuse_slot_name(entry.push_ea, ref.reuse_lane);
        entry.origins = ref.origins;
        entry.mnemonic = "reuse";
        entry.op_class = "gp";
        entry.form = "reuse";
        entry.depth_known = ref.depth_known;
        entry.depth = ref.depth;
        return entry;
    }
    if (ref.kind == PendingRef::Kind::Reserve) {
        PendingEntry entry;
        entry.push_index = kNpos;
        const DecodedInsn& sub = insns_[ref.reserve_index];
        entry.push_ea = sub.ea;
        entry.length = sub.length;
        entry.width_bits = 32;
        entry.value = reserve_slot_name(sub.ea, ref.slot);
        entry.origins = ref.origins;
        entry.mnemonic = "reserve";
        entry.op_class = "gp";
        entry.form = "reserve";
        entry.depth_known = ref.depth_known;
        entry.depth = ref.depth;
        return entry;
    }
    if (ref.kind == PendingRef::Kind::EspSlot) {
        PendingEntry entry;
        entry.push_index = kNpos;
        if (ref.esp_alloc_index < esp_slot_allocs_.size()) {
            const EspSlotAlloc& alloc = esp_slot_allocs_[ref.esp_alloc_index];
            if (alloc.sub_index < insns_.size()) {
                entry.push_ea = insns_[alloc.sub_index].ea;
                entry.length = insns_[alloc.sub_index].length;
            }
            entry.value = "(rt::frame_base() + " +
                          detail::format_u32_literal(static_cast<u32>(0u - alloc.frame_neg_offset)) +
                          ") + " + detail::format_u32_literal(static_cast<u32>(ref.slot * 4));
        }
        entry.width_bits = 32;
        entry.origins = ref.origins;
        entry.mnemonic = "esp_slot";
        entry.op_class = "gp";
        entry.form = "esp_slot";
        entry.depth_known = ref.depth_known;
        entry.depth = ref.depth;
        entry.save_like = false;
        entry.is_addr_slot = true;
        return entry;
    }
    PendingEntry entry;
    entry.push_index = kNpos;
    entry.push_ea = 0;
    entry.length = 0;
    entry.width_bits = 32;
    entry.value = pending_phi_name(blocks_[ref.block].start, ref.slot);
    entry.origins = ref.origins;
    entry.mnemonic = "phi";
    entry.depth_known = ref.depth_known;
    entry.depth = ref.depth;
    entry.save_like = ref.save_like;
    entry.is_addr_slot = ref.is_addr_slot;
    return entry;
}

u8 Lowerer::pending_width(const PendingRef& ref) const {
    if (ref.kind == PendingRef::Kind::Push) {
        return push_width_at(ref.push_index);
    }
    return 32;
}

guest_ea Lowerer::pending_origin_ea(const PendingRef& ref) const {
    if (ref.kind == PendingRef::Kind::Push) {
        return insns_[ref.push_index].ea;
    }
    if (ref.kind == PendingRef::Kind::Reuse &&
        ref.reuse_index < insns_.size()) {
        return insns_[ref.reuse_index].ea;
    }
    if (ref.kind == PendingRef::Kind::Reserve &&
        ref.reserve_index < insns_.size()) {
        return insns_[ref.reserve_index].ea;
    }
    if (!ref.origins.empty() && ref.origins.front() < insns_.size()) {
        return insns_[ref.origins.front()].ea;
    }
    return 0;
}

bool Lowerer::pending_is_save_like(const PendingRef& ref) const {
    if (ref.save_like) return true;
    if (ref.kind == PendingRef::Kind::Push) {
        return push_is_save_like(ref.push_index);
    }
    if (ref.kind == PendingRef::Kind::Reuse) return false;
    if (ref.kind == PendingRef::Kind::Reserve) return false;
    if (ref.kind == PendingRef::Kind::EspSlot) return false;
    // Conservative: a merged slot is save-like when any of its origins is.
    for (const std::size_t origin : ref.origins) {
        if (origin < insns_.size() && push_is_save_like(origin)) return true;
    }
    return false;
}

std::size_t Lowerer::non_save_pending_count(
    const std::vector<PendingRef>& pending) const {
    std::size_t count = 0;
    for (std::size_t k = pending.size(); k-- > 0;) {
        if (pending_is_save_like(pending[k])) break;
        ++count;
    }
    return count;
}

std::size_t Lowerer::non_save_pending_count(
    const std::vector<PendingEntry>& pending) const {
    std::size_t count = 0;
    for (std::size_t k = pending.size(); k-- > 0;) {
        if (pending[k].save_like) break;
        ++count;
    }
    return count;
}

void Lowerer::pop_non_save_pending(std::vector<PendingRef>& pending) const {
    while (!pending.empty() && !pending_is_save_like(pending.back())) {
        pending.pop_back();
    }
}

void Lowerer::pop_non_save_pending(std::vector<PendingEntry>& pending) const {
    while (!pending.empty() && !pending.back().save_like) {
        pending.pop_back();
    }
}

std::vector<PendingRef> Lowerer::simulate_pending(
    std::size_t block, const std::vector<PendingRef>& in,
    std::vector<PendingRef>* retired_out) const {
    return simulate_pending_range(block, in, blocks_[block].end, retired_out);
}

std::vector<PendingRef> Lowerer::simulate_pending_range(
    std::size_t block, const std::vector<PendingRef>& in,
    std::size_t end_index, std::vector<PendingRef>* retired_out) const {
    std::vector<PendingRef> pending = in;
    // Caller-cleanup residual slots: seeded from deterministic cross-block
    // incoming slots and updated in-block. Kept in the same bottom-to-top
    // order as `pending` and reactivated only by a write whose dword offset
    // equals the active pending depth.
    std::vector<PendingRef> retired =
        block < retired_in_.size() ? retired_in_[block]
                                   : std::vector<PendingRef>{};
    const auto reactivate = [&](std::size_t i) {
        if (i >= states_.size() || states_[i].manual_pre) return;
        const DecodedInsn& insn = insns_[i];
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& operand = insn.operands[k];
            u8 width = 0;
            if (!esp_relative_pending_write_shape(insn, operand, &width)) {
                continue;
            }
            const std::size_t off =
                static_cast<std::size_t>(operand.mem.disp / 4);
            if (off != pending.size()) continue;
            const std::size_t lanes = width == 64 ? 2u : 1u;
            if (retired.size() < lanes) continue;
            bool ok = true;
            for (std::size_t q = 0; q < lanes; ++q) {
                const PendingRef& r = retired[retired.size() - 1 - q];
                const bool valid_push =
                    r.kind == PendingRef::Kind::Push && r.push_index != kNpos;
                const bool valid_reuse =
                    r.kind == PendingRef::Kind::Reuse &&
                    r.reuse_index != kNpos && r.reuse_index < insns_.size() &&
                    !states_[r.reuse_index].manual_pre && !r.is_addr_slot;
                if ((!valid_push && !valid_reuse) || r.width_bits != 32) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            retired.resize(retired.size() - lanes);
            if (lanes == 2) {
                pending.insert(pending.begin(),
                               pending_ref_from_reuse(i, 1));
                pending.insert(pending.begin() + 1,
                               pending_ref_from_reuse(i, 0));
            } else {
                pending.insert(pending.begin(),
                               pending_ref_from_reuse(i, 0));
            }
        }
    };
    const std::size_t limit = std::min(end_index, blocks_[block].end);
    for (std::size_t i = blocks_[block].begin; i < limit; ++i) {
        const DecodedInsn& insn = insns_[i];
        if (states_[i].structural) {
            if (states_[i].clears_pending) {
                std::size_t words = 0;
                if (!plain_add_esp_cleanup_delta(insn, &words)) {
                    pending.clear();
                    retired.clear();
                } else if (words < pending.size()) {
                    if (!try_pop_pending_words(pending, words)) {
                        pending.clear();
                        retired.clear();
                    }
                } else {
                    const std::size_t take = pending.size();
                    if (take > 0 && !try_pop_pending_words(pending, take)) {
                        pending.clear();
                        retired.clear();
                    } else {
                        const std::size_t remaining = words - take;
                        if (retired.size() >= remaining) {
                            retired.resize(retired.size() - remaining);
                        } else {
                            pending.clear();
                            retired.clear();
                        }
                    }
                }
            }
            if (states_[i].reserve_slots > 0) {
                append_reserve_refs(pending, i);
            }
            const auto esp_it = esp_slot_by_sub_.find(i);
            if (esp_it != esp_slot_by_sub_.end()) {
                append_esp_slot_refs(pending, esp_it->second);
            }
            continue;
        }
        if (insn.op == Op::Push) {
            pending.push_back(pending_ref_from_push(i));
        } else if (insn.op == Op::Pop) {
            // P1.9: a manual non-call Pop does not silently consume pending.
            if (states_[i].manual_pre) {
                retired.clear();
                continue;
            }
            if (!pending.empty()) {
                if (!pending.back().is_addr_slot) {
                    pending.pop_back();
                }
            } else if (!retired.empty()) {
                u8 reg = 0xFF;
                if (is_plain_r32_pop(insn, &reg) && reg <= 2) {
                    const bool concrete =
                        retired.back().kind == PendingRef::Kind::Push &&
                        retired.back().push_index != kNpos;
                    if (concrete || register_dead_after(i, reg)) {
                        retired.pop_back();
                    }
                }
            }
        } else if (insn.op == Op::Call) {
            if (insn.branch != BranchKind::Direct) {
                const IndirectOverride* ov = find_indirect_override(insn.ea);
                if (ov != nullptr) {
                    // S2c: an override consumes only its stack_args top
                    // pushes; any extra pending pushes are retained.
                    for (u8 k = 0; k < ov->stack_args && !pending.empty();
                         ++k) {
                        pending.pop_back();
                    }
                    continue;
                }
            }
            const guest_ea target =
                insn.branch == BranchKind::Direct && insn.branch_target
                    ? *insn.branch_target
                    : 0;
            const CallGate gate = evaluate_call_gate(
                i, target, pending.size(), pending_ref_all_32(pending),
                non_save_pending_count(pending));
            const DirectPendingEffect effect =
                direct_pending_effect(i, gate, pending.size());
            if (effect == DirectPendingEffect::PopSlots) {
                if (!try_pop_pending_words(pending, gate.slots)) {
                    pending.clear();
                    retired.clear();
                }
            } else if (effect == DirectPendingEffect::ClearAll) {
                const std::size_t arg_window =
                    non_save_pending_count(pending);
                const bool dual_use =
                    gate.kind == CallGate::Kind::LiveTyped &&
                    gate.slots > arg_window;
                if (direct_caller_cleanup_call(i, pending)) {
                    if (dual_use) {
                        retired.insert(retired.end(), pending.begin(),
                                       pending.end());
                        pending.clear();
                    } else {
                        const std::size_t base = pending.size() - arg_window;
                        retired.insert(retired.end(), pending.begin() + base,
                                       pending.end());
                        pending.erase(pending.begin() + base, pending.end());
                    }
                } else {
                    retired.clear();
                    if (dual_use) {
                        pending.clear();
                    } else {
                        pop_non_save_pending(pending);
                    }
                }
            }
        } else if (states_[i].manual_pre) {
            retired.clear();
        } else {
            reactivate(i);
        }
    }
    if (retired_out != nullptr) *retired_out = std::move(retired);
    return pending;
}

// Drops a tentative `sub esp, N` reserve owner and restores any `mov r32, esp`
// alias instruction that had been folded as a structural no-op.
void Lowerer::invalidate_reserve_owner(std::size_t sub_index) {
    states_[sub_index].reserve_slots = 0;
    states_[sub_index].clears_pending = true;
    const std::size_t owner_block = block_of_insn(sub_index);
    for (std::size_t j = sub_index + 1;
         owner_block != kNpos && owner_block < blocks_.size() &&
         j < blocks_[owner_block].end;
         ++j) {
        if (insns_[j].op == Op::Call) break;
        if (states_[j].reserve_owner == sub_index) {
            states_[j].reserve_owner = kNpos;
            states_[j].has_reserve_alias = false;
            if (states_[j].reserve_alias_mov) {
                states_[j].reserve_alias_mov = false;
                states_[j].structural = false;
                states_[j].structural_noop = false;
                check_instruction(j);
            }
        }
    }
}

void Lowerer::invalidate_reserve_candidates() {
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].reserve_slots == 0) continue;
        bool ok = true;
        const std::size_t block = block_of_insn(i);
        if (ok && (block == kNpos || block >= blocks_.size() ||
                   !blocks_[block].reachable)) {
            ok = false;
        }
        std::size_t call_index = kNpos;
        if (ok) {
            for (std::size_t j = i + 1; j < blocks_[block].end; ++j) {
                if (insns_[j].op == Op::Call) {
                    call_index = j;
                    break;
                }
                if (states_[j].manual_pre) {
                    ok = false;
                    break;
                }
                if (states_[j].structural && !states_[j].structural_noop) {
                    ok = false;
                    break;
                }
                if (!ok) break;
            }
        }
        if (ok && (call_index == kNpos || call_index >= states_.size() ||
                   states_[call_index].manual_pre ||
                   states_[call_index].structural)) {
            ok = false;
        }
        if (!ok) {
            invalidate_reserve_owner(i);
        }
    }
}

bool Lowerer::reserve_block_consumed(std::size_t sub_index) const {
    if (sub_index >= states_.size() ||
        states_[sub_index].reserve_slots == 0) {
        return true;
    }
    const std::size_t slots = states_[sub_index].reserve_slots;
    const std::size_t block = block_of_insn(sub_index);
    if (block == kNpos || block >= blocks_.size() ||
        block >= pending_in_.size()) {
        return false;
    }
    std::size_t call_index = kNpos;
    for (std::size_t j = sub_index + 1; j < blocks_[block].end; ++j) {
        if (insns_[j].op == Op::Call) {
            call_index = j;
            break;
        }
    }
    if (call_index == kNpos) return false;
    std::vector<PendingRef> pending =
        simulate_pending_range(block, pending_in_[block], call_index);
    if (pending.size() < slots) return false;
    std::size_t base = kNpos;
    for (std::size_t q = 0; q < pending.size(); ++q) {
        const PendingRef& ref = pending[q];
        if (ref.kind != PendingRef::Kind::Reserve ||
            ref.reserve_index != sub_index) {
            continue;
        }
        if (ref.slot == slots - 1 && base == kNpos) {
            base = q;
        } else if (base == kNpos) {
            return false;
        }
    }
    if (base == kNpos || base + slots > pending.size()) return false;
    for (std::size_t a = 0; a < slots; ++a) {
        const PendingRef& ref = pending[base + a];
        if (ref.kind != PendingRef::Kind::Reserve ||
            ref.reserve_index != sub_index ||
            ref.slot != slots - 1 - a) {
            return false;
        }
    }
    for (std::size_t q = 0; q < pending.size(); ++q) {
        if (q >= base && q < base + slots) continue;
        const PendingRef& ref = pending[q];
        if (ref.kind == PendingRef::Kind::Reserve &&
            ref.reserve_index == sub_index) {
            return false;
        }
    }
    const auto reserve_left = [&](const std::vector<PendingRef>& list) {
        for (const PendingRef& ref : list) {
            if (ref.kind == PendingRef::Kind::Reserve &&
                ref.reserve_index == sub_index) {
                return true;
            }
        }
        return false;
    };
    const auto apply_call = [&](std::size_t call_index,
                                std::vector<PendingRef>& list) -> bool {
        if (call_index >= states_.size() ||
            call_index >= insns_.size() ||
            states_[call_index].manual_pre ||
            states_[call_index].structural) {
            return false;
        }
        const DecodedInsn& call = insns_[call_index];
        if (call.op != Op::Call) return false;
        if (call.branch != BranchKind::Direct) {
            if (call_index >= indirect_plans_.size()) return false;
            const IndirectPlan& plan = indirect_plans_[call_index];
            if (!plan.valid || !plan.live) return false;
            if (!pending_ref_all_32(list)) return false;
            if (plan.stack_args > list.size()) return false;
            return try_pop_pending_words(list, plan.stack_args);
        }
        if (!call.branch_target) return false;
        if (!pending_ref_all_32(list)) return false;
        const CallGate gate = evaluate_call_gate(
            call_index, *call.branch_target, list.size(), true);
        if (gate.kind == CallGate::Kind::LiveImport) {
            const EmitImportContract* contract =
                find_import_contract(gate.target.slot_ea);
            if (contract == nullptr || contract->shim_name.empty()) {
                if (list.size() > 255) return false;
                list.clear();
                return true;
            }
            if (target_abs_slot_written(contract->slot_ea)) return false;
            if (contract->is_cdecl_varargs) {
                if (list.size() < contract->stack_slots ||
                    list.size() > 255) {
                    return false;
                }
            } else if (contract->state != ImportContractState::Usable ||
                       list.size() != contract->stack_slots) {
                return false;
            }
            list.clear();
            return true;
        }
        if (gate.kind != CallGate::Kind::LiveTyped ||
            gate.target.abi == nullptr) {
            return false;
        }
        const DirectPendingEffect effect =
            direct_pending_effect(call_index, gate, list.size());
        if (effect == DirectPendingEffect::ClearAll) {
            list.clear();
            return true;
        }
        if (effect == DirectPendingEffect::PopSlots) {
            return try_pop_pending_words(list, gate.slots);
        }
        return effect == DirectPendingEffect::KeepAll;
    };
    if (!apply_call(call_index, pending)) return false;
    if (!reserve_left(pending)) return true;
    // A nested call (for example a stdcall helper that pops only its own
    // top push) may leave the reservations pending for a later call or
    // explicit cleanup in the same block. Continue the exact pending
    // evolution and require the reservation to disappear before any branch
    // or block end.
    for (std::size_t j = call_index + 1; j < blocks_[block].end; ++j) {
        const DecodedInsn& d = insns_[j];
        if (states_[j].structural) {
            if (states_[j].clears_pending) {
                std::size_t words = 0;
                if (!(plain_add_esp_cleanup_delta(d, &words) &&
                      try_pop_pending_words(pending, words))) {
                    pending.clear();
                }
            }
            if (states_[j].reserve_slots > 0) {
                append_reserve_refs(pending, j);
            }
            if (!reserve_left(pending)) return true;
            continue;
        }
        if (states_[j].manual_pre) return false;
        if (d.op == Op::Push) {
            if (d.operand_width_bits != 32 ||
                (d.stack_width_bits != 0 && d.stack_width_bits != 32) ||
                d.operand_count != 1) {
                return false;
            }
            pending.push_back(pending_ref_from_push(j));
            continue;
        }
        if (d.op == Op::Pop) {
            if (!pending.empty()) pending.pop_back();
            if (!reserve_left(pending)) return true;
            continue;
        }
        if (d.op == Op::Call) {
            if (!apply_call(j, pending)) return false;
            if (!reserve_left(pending)) return true;
            continue;
        }
        if (d.op == Op::Jmp || d.op == Op::Jcc || d.op == Op::Ret ||
            d.op == Op::Int3 || d.op == Op::Leave ||
            is_unmodeled_stack_effect(d) ||
            (d.gpr_write_mask & gpr_bit(4)) != 0) {
            return false;
        }
        for (u8 k = 0; k < d.operand_count; ++k) {
            const Operand& op = d.operands[k];
            if (op.kind == OperandKind::Reg &&
                (op.reg.cls == RegClass::Gpr32 ||
                 op.reg.cls == RegClass::Gpr16) &&
                op.reg.index == 4) {
                return false;
            }
            if (op.kind == OperandKind::Mem &&
                ((op.mem.has_base && op.mem.base.index == 4) ||
                 (op.mem.has_index && op.mem.index.index == 4))) {
                return false;
            }
        }
    }
    return !reserve_left(pending);
}

bool Lowerer::simulate_pending_lost(std::size_t block, bool lost) const {
    for (std::size_t i = blocks_[block].begin; i < blocks_[block].end; ++i) {
        if (states_[i].structural) {
            if (states_[i].clears_pending) lost = false;
            continue;
        }
        const DecodedInsn& insn = insns_[i];
        if (insn.op == Op::Push || insn.op == Op::Pop) continue;
        if (insn.op == Op::Call) {
            // Explicit indirect overrides carry exact stack_args just like
            // direct/auto-inferred calls, so do not preserve incoming taint.
            lost = false;
            continue;
        }
        if (insn.op == Op::Jmp) {
            if (insn.branch == BranchKind::Direct && insn.branch_target &&
                block_for_start(*insn.branch_target) != kNpos) {
                continue;
            }
            lost = false;
            continue;
        }
        if (insn.op == Op::Jcc) continue;
        if (insn.op == Op::Ret) {
            lost = false;
            continue;
        }
    }
    return lost;
}

void Lowerer::compute_pending_lost_taint(const std::vector<bool>& conflict,
                                         std::vector<bool>& lost) const {
    const std::size_t count = blocks_.size();
    lost.assign(count, false);
    if (entry_block_ == kNpos) return;
    std::vector<bool> out_lost(count, false);
    std::vector<bool> queued(count, false);
    std::vector<std::size_t> work;
    work.reserve(count);
    for (std::size_t b = 0; b < count; ++b) {
        queued[b] = true;
        work.push_back(b);
    }
    std::size_t edge_count = 0;
    for (std::size_t b = 0; b < count; ++b) {
        edge_count += blocks_[b].succ.size();
    }
    const std::size_t relaxation_limit = count + edge_count + 1;
    std::size_t relaxations = 0;
    std::size_t cursor = 0;
    bool converged = true;
    while (cursor < work.size()) {
        if (++relaxations > relaxation_limit) {
            converged = false;
            break;
        }
        const std::size_t b = work[cursor++];
        queued[b] = false;
        bool in_lost = b < conflict.size() && conflict[b];
        if (!in_lost && b != entry_block_) {
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (out_lost[p]) {
                    in_lost = true;
                    break;
                }
            }
        }
        bool changed = false;
        if (in_lost != lost[b]) {
            lost[b] = in_lost;
            changed = true;
        }
        const bool out = simulate_pending_lost(b, in_lost);
        if (out != out_lost[b]) {
            out_lost[b] = out;
            changed = true;
        }
        if (!changed || is_noreturn_block_end(b)) continue;
        for (const std::size_t s : blocks_[b].succ) {
            if (!blocks_[s].reachable) continue;
            if (queued[s]) continue;
            queued[s] = true;
            work.push_back(s);
        }
    }
    if (!converged) {
        lost.assign(count, true);
    }
}

bool Lowerer::pending_merge_eligible(
    std::size_t block, const std::vector<std::size_t>& preds,
    const std::vector<bool>& lost) const {
    if (block == entry_block_ || block >= blocks_.size() ||
        !blocks_[block].reachable) {
        return false;
    }
    if (preds.size() < 2) return false;
    std::size_t k = 0;
    for (std::size_t idx = 0; idx < preds.size(); ++idx) {
        const std::size_t p = preds[idx];
        if (p < lost.size() && simulate_pending_lost(p, lost[p])) return false;
        if (idx == 0) {
            k = pending_out_[p].size();
        } else if (pending_out_[p].size() != k) {
            return false;
        }
    }
    if (k == 0 || k > 256) return false;
    // Identical predecessor stacks propagate through the baseline rule; they
    // never need Phi slots.
    for (std::size_t idx = 1; idx < preds.size(); ++idx) {
        if (!pending_ref_stack_same_identity(pending_out_[preds.front()],
                                             pending_out_[preds[idx]])) {
            break;
        }
        if (idx + 1 == preds.size()) return false;
    }
    for (std::size_t i = 0; i < k; ++i) {
        const auto ref_is_addr = [](const PendingRef& r) {
            return r.kind == PendingRef::Kind::EspSlot ||
                   (r.kind == PendingRef::Kind::Phi && r.is_addr_slot);
        };
        const bool expect_addr = ref_is_addr(pending_out_[preds.front()][i]);
        for (const std::size_t p : preds) {
            const PendingRef& ref = pending_out_[p][i];
            if (ref.width_bits != 32) return false;
            if (ref_is_addr(ref) != expect_addr) return false;
            if (expect_addr) continue;
            if (ref.origins.empty()) return false;
            if (ref.kind == PendingRef::Kind::Phi && ref.width_bits != 32) {
                return false;
            }
            for (const std::size_t o : ref.origins) {
                if (o >= insns_.size() || o >= states_.size()) return false;
                if (insns_[o].op != Op::Push) return false;
                if (states_[o].structural || states_[o].manual_pre) return false;
                if (push_width_at(o) != 32) return false;
            }
        }
    }
    return true;
}

void Lowerer::compute_pending_flow() {
    call_esp_slot_feed_.clear();
    const std::size_t count = blocks_.size();
    pending_merge_join_.assign(count, false);
    pending_merge_arity_.assign(count, 0);
    pending_cyclic_.assign(count, false);
    pending_in_.assign(count, {});
    pending_out_.assign(count, {});
    retired_in_.assign(count, {});
    retired_out_.assign(count, {});
    bool changed = true;
    std::size_t iterations = 0;
    while (changed && iterations++ < 64) {
        changed = false;
        for (std::size_t b = 0; b < count; ++b) {
            std::vector<PendingRef> in;
            if (b != entry_block_) {
                bool any = false;
                bool same = true;
                std::vector<PendingRef> first;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (!any) {
                        first = pending_out_[p];
                        any = true;
                    } else if (!pending_ref_stack_same_identity(
                                   pending_out_[p], first)) {
                        same = false;
                    }
                }
                // P1.7: propagate when all reachable predecessors agree
                // exactly; otherwise the join consumes nothing.
                if (any && same) in = first;
            }
            if (in.size() > 256) in.clear();
            if (!pending_ref_stack_same_identity(in, pending_in_[b])) {
                pending_in_[b] = in;
                changed = true;
            }
            std::vector<PendingRef> r_in;
            if (b != entry_block_) {
                bool r_any = false;
                bool r_same_size = true;
                std::size_t r_size = 0;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (!r_any) {
                        r_size = retired_out_[p].size();
                        r_any = true;
                    } else if (retired_out_[p].size() != r_size) {
                        r_same_size = false;
                        break;
                    }
                }
                if (r_any && r_same_size && r_size <= 256) {
                    r_in.resize(r_size);
                    for (std::size_t k = 0; k < r_size; ++k) {
                        bool r_ok = true;
                        bool r_first = true;
                        PendingRef r_ref;
                        for (const std::size_t p : block_preds_[b]) {
                            if (!blocks_[p].reachable ||
                                is_noreturn_block_end(p)) {
                                continue;
                            }
                            const PendingRef& cand = retired_out_[p][k];
                            if (cand.kind != PendingRef::Kind::Push ||
                                cand.width_bits != 32 ||
                                cand.push_index == kNpos) {
                                r_ok = false;
                                break;
                            }
                            if (r_first) {
                                r_ref = cand;
                                r_first = false;
                            } else if (cand.push_index != r_ref.push_index) {
                                r_ok = false;
                                break;
                            }
                        }
                        if (r_ok && !r_first) r_in[k] = r_ref;
                    }
                }
            }
            if (!pending_ref_stack_same_identity(r_in, retired_in_[b])) {
                retired_in_[b] = std::move(r_in);
                changed = true;
            }
            std::vector<PendingRef> r_out;
            std::vector<PendingRef> out =
                simulate_pending(b, pending_in_[b], &r_out);
            if (out.size() > 256) out.clear();
            if (r_out.size() > 256) r_out.clear();
            if (!pending_ref_stack_same_identity(r_out, retired_out_[b])) {
                retired_out_[b] = std::move(r_out);
                changed = true;
            }
            if (!pending_ref_stack_same_identity(out, pending_out_[b])) {
                pending_out_[b] = out;
                changed = true;
            }
        }
    }
    pending_fixed_point_failed_ = changed;
    if (!changed) {
        // Strongly connected components over the reachable CFG (same edge
        // definition as the acyclic merge pass below): loop SCC blocks are
        // frozen for that pass. `scc_id` / `loop_sccs` also feed the
        // save-like seed widening just below.
        std::vector<bool> cyclic(count, false);
        std::vector<std::size_t> scc_id(count, kNpos);
        std::vector<std::vector<std::size_t>> loop_sccs;
        {
            std::vector<int> index(count, -1);
            std::vector<int> low(count, 0);
            std::vector<bool> on_stack(count, false);
            std::vector<std::size_t> stack;
            int next_index = 0;
            std::function<void(std::size_t)> strong = [&](std::size_t v) {
                index[v] = low[v] = next_index++;
                stack.push_back(v);
                on_stack[v] = true;
                if (!is_noreturn_block_end(v)) {
                    for (const std::size_t s : blocks_[v].succ) {
                        if (s >= count || !blocks_[s].reachable) continue;
                        if (index[s] == -1) {
                            strong(s);
                            low[v] = std::min(low[v], low[s]);
                        } else if (on_stack[s]) {
                            low[v] = std::min(low[v], index[s]);
                        }
                    }
                }
                if (low[v] != index[v]) return;
                std::vector<std::size_t> members;
                for (;;) {
                    const std::size_t w = stack.back();
                    stack.pop_back();
                    on_stack[w] = false;
                    members.push_back(w);
                    if (w == v) break;
                }
                bool loop = members.size() > 1;
                if (!loop && !is_noreturn_block_end(v)) {
                    for (const std::size_t s : blocks_[v].succ) {
                        if (s == v) loop = true;
                    }
                }
                if (loop) {
                    for (const std::size_t w : members) cyclic[w] = true;
                }
                if (members.size() > 1) {
                    const std::size_t id = loop_sccs.size();
                    loop_sccs.push_back(members);
                    for (const std::size_t w : members) scc_id[w] = id;
                }
            };
            for (std::size_t b = 0; b < count; ++b) {
                if (!blocks_[b].reachable || index[b] != -1) continue;
                strong(b);
            }
        }
        pending_cyclic_ = cyclic;

        // Optimistically propagate callee-save-like bottom prefixes across
        // cycles (e.g. `push esi` before a loop, `pop esi` after the loop).
        // Seed blocks whose incoming pending is empty and whose non-empty
        // reachable predecessors share a common `save_like` prefix, then verify
        // that every seeded block reaches a true fixed point where all
        // reachable predecessors agree. A candidate inside a multi-block loop
        // SCC may instead seed its whole SCC with the shared prefix, but only
        // after the SCC conditions below hold and the same trial/all_valid
        // verification passes; a failed seed group is revoked as a whole.
        std::size_t seed_rounds = 0;
        bool any_commit_round = true;
        while (any_commit_round) {
            any_commit_round = false;
            if (seed_rounds++ >= count + 1) {
                // Bound the commit/recompute loop; declare the fixed point
                // failed (existing fail-closed path clears all pending).
                pending_fixed_point_failed_ = true;
                changed = true;
                break;
            }
            std::vector<bool> seeded(count, false);
            std::vector<std::vector<PendingRef>> seed_val(count);
            std::vector<std::size_t> seed_group(count, kNpos);
            std::vector<bool> group_widened;
            std::vector<std::vector<std::size_t>> groups;
            std::vector<bool> has_cand(count, false);
            std::vector<std::vector<PendingRef>> cand_val(count);
            for (std::size_t b = 0; b < count; ++b) {
                if (b == entry_block_ || !blocks_[b].reachable ||
                    !pending_in_[b].empty()) {
                    continue;
                }
                std::vector<PendingRef> prefix;
                bool has_prefix = false;
                bool ok = true;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (pending_out_[p].empty()) continue;
                    std::vector<PendingRef> p_prefix;
                    for (const PendingRef& ref : pending_out_[p]) {
                        if (!pending_is_save_like(ref)) break;
                        p_prefix.push_back(ref);
                    }
                    if (p_prefix.empty()) {
                        ok = false;
                        break;
                    }
                    if (!has_prefix) {
                        prefix = std::move(p_prefix);
                        has_prefix = true;
                    } else if (!pending_ref_stack_same_identity(p_prefix, prefix)) {
                        ok = false;
                        break;
                    }
                }
                if (!ok || !has_prefix) continue;
                if (prefix.empty() || prefix.size() > 256) continue;
                bool seed_refs_ok = true;
                for (const PendingRef& ref : prefix) {
                    if (ref.kind != PendingRef::Kind::Push ||
                        !pending_is_save_like(ref) || ref.width_bits != 32) {
                        seed_refs_ok = false;
                        break;
                    }
                }
                if (!seed_refs_ok) continue;
                has_cand[b] = true;
                cand_val[b] = std::move(prefix);
            }
            // Widen a multi-block loop SCC when every member has empty
            // incoming pending and all candidates in the SCC share the same
            // save-like push prefix.
            std::vector<bool> widen_scc(loop_sccs.size(), false);
            std::vector<std::vector<PendingRef>> scc_seed(loop_sccs.size());
            for (std::size_t id = 0; id < loop_sccs.size(); ++id) {
                bool any_cand = false;
                bool widen_ok = true;
                bool has_shared = false;
                std::vector<PendingRef> shared;
                for (const std::size_t w : loop_sccs[id]) {
                    if (!pending_in_[w].empty()) {
                        widen_ok = false;
                        break;
                    }
                    if (!has_cand[w]) continue;
                    any_cand = true;
                    if (!has_shared) {
                        shared = cand_val[w];
                        has_shared = true;
                    } else if (!pending_ref_stack_same_identity(
                                   cand_val[w], shared)) {
                        widen_ok = false;
                        break;
                    }
                }
                if (!any_cand || !has_shared) widen_ok = false;
                if (widen_ok && (shared.empty() || shared.size() > 256)) {
                    widen_ok = false;
                }
                if (widen_ok) {
                    widen_scc[id] = true;
                    scc_seed[id] = std::move(shared);
                }
            }
            for (std::size_t b = 0; b < count; ++b) {
                if (!has_cand[b]) continue;
                const std::size_t id = scc_id[b];
                if (id != kNpos && widen_scc[id]) continue;  // seeded via SCC
                seeded[b] = true;
                seed_val[b] = cand_val[b];
                seed_group[b] = groups.size();
                groups.push_back({b});
                group_widened.push_back(false);
            }
            for (std::size_t id = 0; id < loop_sccs.size(); ++id) {
                if (!widen_scc[id]) continue;
                const std::size_t gid = groups.size();
                groups.push_back(loop_sccs[id]);
                group_widened.push_back(true);
                for (const std::size_t w : loop_sccs[id]) {
                    seeded[w] = true;
                    seed_val[w] = scc_seed[id];
                    seed_group[w] = gid;
                }
            }
            bool any_seeded = false;
            for (std::size_t b = 0; b < count; ++b) {
                if (seeded[b]) {
                    any_seeded = true;
                    break;
                }
            }
            if (!any_seeded) break;
            while (any_seeded) {
                std::vector<std::vector<PendingRef>> trial_in = pending_in_;
                std::vector<std::vector<PendingRef>> trial_out = pending_out_;
                for (std::size_t b = 0; b < count; ++b) {
                    if (seeded[b]) {
                        trial_in[b] = seed_val[b];
                        trial_out[b] = simulate_pending(b, trial_in[b]);
                        if (trial_out[b].size() > 256) trial_out[b].clear();
                    }
                }
                bool trial_changed = true;
                std::size_t trial_iter = 0;
                while (trial_changed && trial_iter++ < 64) {
                    trial_changed = false;
                    for (std::size_t b = 0; b < count; ++b) {
                        if (b == entry_block_ || !blocks_[b].reachable) continue;
                        std::vector<PendingRef> in;
                        if (seeded[b]) {
                            in = seed_val[b];
                        } else {
                            bool any = false;
                            bool same = true;
                            std::vector<PendingRef> first;
                            for (const std::size_t p : block_preds_[b]) {
                                if (!blocks_[p].reachable ||
                                    is_noreturn_block_end(p)) {
                                    continue;
                                }
                                if (!any) {
                                    first = trial_out[p];
                                    any = true;
                                } else if (!pending_ref_stack_same_identity(
                                               trial_out[p], first)) {
                                    same = false;
                                }
                            }
                            if (any && same) in = first;
                        }
                        if (in.size() > 256) in.clear();
                        if (!pending_ref_stack_same_identity(in, trial_in[b])) {
                            trial_in[b] = in;
                            trial_changed = true;
                        }
                        std::vector<PendingRef> out =
                            simulate_pending(b, trial_in[b]);
                        if (out.size() > 256) out.clear();
                        if (!pending_ref_stack_same_identity(out, trial_out[b])) {
                            trial_out[b] = out;
                            trial_changed = true;
                        }
                    }
                }
                if (trial_changed) {
                    break;
                }
                bool all_valid = true;
                const std::size_t group_count = groups.size();
                std::vector<bool> bad_group(group_count, false);
                for (std::size_t b = 0; b < count; ++b) {
                    if (!seeded[b]) continue;
                    bool preds_agree = true;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                            continue;
                        }
                        if (!pending_ref_stack_same_identity(trial_out[p],
                                                             seed_val[b])) {
                            preds_agree = false;
                            break;
                        }
                    }
                    const std::size_t gid = seed_group[b];
                    bool self_ok = true;
                    if (gid != kNpos && group_widened[gid]) {
                        self_ok = pending_ref_stack_same_identity(
                            simulate_pending(b, seed_val[b]), seed_val[b]);
                    }
                    if (!preds_agree || !self_ok) {
                        all_valid = false;
                        if (gid != kNpos) bad_group[gid] = true;
                    }
                }
                if (!all_valid) {
                    for (std::size_t gid = 0; gid < group_count; ++gid) {
                        if (!bad_group[gid]) continue;
                        if (group_widened[gid]) {
                            // All-or-nothing: drop every widened member, then
                            // retry the pre-existing per-candidate seed for
                            // this SCC (old candidate semantics).
                            for (const std::size_t w : groups[gid]) {
                                seeded[w] = false;
                            }
                            for (const std::size_t w : groups[gid]) {
                                if (!has_cand[w]) continue;
                                seeded[w] = true;
                                seed_val[w] = cand_val[w];
                                seed_group[w] = groups.size();
                                groups.push_back({w});
                                group_widened.push_back(false);
                            }
                        } else {
                            for (const std::size_t w : groups[gid]) {
                                seeded[w] = false;
                            }
                        }
                    }
                    any_seeded = false;
                    for (std::size_t b = 0; b < count; ++b) {
                        if (seeded[b]) {
                            any_seeded = true;
                            break;
                        }
                    }
                    continue;
                }
                if (all_valid) {
                    pending_in_ = std::move(trial_in);
                    pending_out_ = std::move(trial_out);
                    any_commit_round = true;
                    break;
                }
            }
        }
        // L1: Single-block stack-neutral, call-free self-loop propagation.
        // A self-loop block with exactly one non-self reachable predecessor
        // and one self-edge predecessor that performs no push/pop/call/esp
        // write preserves its entry pending stack verbatim (including plain
        // argument pushes and EspSlot address slots). All pending entries are
        // verified to be snapshot/frame-base/function-scoped before seeding.
        for (;;) {
            std::vector<bool> l1_seeded(count, false);
            std::vector<std::vector<PendingRef>> l1_seed_val(count);
            bool any_l1_seeded = false;
            for (std::size_t b = 0; b < count; ++b) {
                if (b == entry_block_ || !blocks_[b].reachable ||
                    !pending_in_[b].empty()) {
                    continue;
                }
                std::size_t self_preds = 0;
                std::size_t other_preds = 0;
                std::size_t entry_pred = kNpos;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (p == b) {
                        ++self_preds;
                    } else {
                        ++other_preds;
                        entry_pred = p;
                    }
                }
                if (self_preds != 1 || other_preds != 1 ||
                    entry_pred == kNpos) {
                    continue;
                }
                const std::vector<PendingRef>& seed = pending_out_[entry_pred];
                if (seed.empty() || seed.size() > 256) continue;
                bool neutral = true;
                for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                     ++i) {
                    const DecodedInsn& insn = insns_[i];
                    if (states_[i].manual_pre || states_[i].clears_pending ||
                        states_[i].reserve_slots > 0 ||
                        esp_slot_by_sub_.count(i) != 0) {
                        neutral = false;
                        break;
                    }
                    if (insn.op == Op::Push || insn.op == Op::Pop ||
                        insn.op == Op::Call || insn.op == Op::Leave ||
                        is_unmodeled_stack_effect(insn)) {
                        neutral = false;
                        break;
                    }
                    if ((insn.gpr_write_mask & gpr_bit(4)) != 0) {
                        neutral = false;
                        break;
                    }
                    for (u8 k = 0; k < insn.operand_count; ++k) {
                        u8 width = 0;
                        if (esp_relative_pending_write_shape(
                                insn, insn.operands[k], &width)) {
                            neutral = false;
                            break;
                        }
                    }
                    if (!neutral) break;
                }
                if (!neutral) continue;
                bool refs_safe = true;
                for (const PendingRef& ref : seed) {
                    if (ref.kind == PendingRef::Kind::Push) {
                        if (ref.push_index >= insns_.size() ||
                            ref.push_index >= states_.size() ||
                            insns_[ref.push_index].op != Op::Push ||
                            states_[ref.push_index].structural ||
                            states_[ref.push_index].manual_pre) {
                            refs_safe = false;
                            break;
                        }
                    } else if (ref.kind == PendingRef::Kind::EspSlot ||
                               ref.kind == PendingRef::Kind::Reuse ||
                               ref.kind == PendingRef::Kind::Phi) {
                        // Pure frame-base address or function-scoped snapshot.
                    } else {
                        // Kind::Reserve is block-scoped and cannot cross blocks.
                        refs_safe = false;
                        break;
                    }
                }
                if (!refs_safe) continue;
                if (!pending_ref_stack_same_identity(simulate_pending(b, seed),
                                                     seed)) {
                    continue;
                }
                l1_seeded[b] = true;
                l1_seed_val[b] = seed;
                any_l1_seeded = true;
            }
            if (!any_l1_seeded) break;
            bool committed = false;
            while (any_l1_seeded) {
                std::vector<std::vector<PendingRef>> trial_in = pending_in_;
                std::vector<std::vector<PendingRef>> trial_out = pending_out_;
                for (std::size_t b = 0; b < count; ++b) {
                    if (l1_seeded[b]) {
                        trial_in[b] = l1_seed_val[b];
                        trial_out[b] = simulate_pending(b, trial_in[b]);
                        if (trial_out[b].size() > 256) trial_out[b].clear();
                    }
                }
                bool trial_changed = true;
                std::size_t trial_iter = 0;
                while (trial_changed && trial_iter++ < 64) {
                    trial_changed = false;
                    for (std::size_t b = 0; b < count; ++b) {
                        if (b == entry_block_ || !blocks_[b].reachable) {
                            continue;
                        }
                        std::vector<PendingRef> in;
                        if (l1_seeded[b]) {
                            in = l1_seed_val[b];
                        } else {
                            bool any = false;
                            bool same = true;
                            std::vector<PendingRef> first;
                            for (const std::size_t p : block_preds_[b]) {
                                if (!blocks_[p].reachable ||
                                    is_noreturn_block_end(p)) {
                                    continue;
                                }
                                if (!any) {
                                    first = trial_out[p];
                                    any = true;
                                } else if (!pending_ref_stack_same_identity(
                                               trial_out[p], first)) {
                                    same = false;
                                }
                            }
                            if (any && same) in = first;
                        }
                        if (in.size() > 256) in.clear();
                        if (!pending_ref_stack_same_identity(in,
                                                             trial_in[b])) {
                            trial_in[b] = in;
                            trial_changed = true;
                        }
                        std::vector<PendingRef> out =
                            simulate_pending(b, trial_in[b]);
                        if (out.size() > 256) out.clear();
                        if (!pending_ref_stack_same_identity(out,
                                                             trial_out[b])) {
                            trial_out[b] = out;
                            trial_changed = true;
                        }
                    }
                }
                if (trial_changed) {
                    break;
                }
                bool all_valid = true;
                for (std::size_t b = 0; b < count; ++b) {
                    if (!l1_seeded[b]) continue;
                    bool preds_agree = true;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                            continue;
                        }
                        if (!pending_ref_stack_same_identity(trial_out[p],
                                                             l1_seed_val[b])) {
                            preds_agree = false;
                            break;
                        }
                    }
                    if (!preds_agree) {
                        l1_seeded[b] = false;
                        all_valid = false;
                    }
                }
                if (all_valid) {
                    pending_in_ = std::move(trial_in);
                    pending_out_ = std::move(trial_out);
                    committed = true;
                    break;
                }
                any_l1_seeded = false;
                for (std::size_t b = 0; b < count; ++b) {
                    if (l1_seeded[b]) {
                        any_l1_seeded = true;
                        break;
                    }
                }
            }
            if (!committed) break;
        }
    }
    pending_join_conflict_.assign(count, false);
    if (changed) {
        // No fixed point (a loop that pushes without consuming): fail closed
        // for pending propagation; leftover pushes become manual spots.
        for (std::size_t b = 0; b < count; ++b) {
            pending_in_[b].clear();
            pending_out_[b].clear();
            pending_join_conflict_[b] = true;
        }
    } else {
        // S2c: a block whose reachable predecessors disagree on pending_out
        // has an incomplete pending stack. Record it so indirect calls in the
        // block are not inferred from a truncated stack.
        for (std::size_t b = 0; b < count; ++b) {
            if (b == entry_block_) continue;
            bool any = false;
            bool same = true;
            std::vector<PendingRef> first;
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (!any) {
                    first = pending_out_[p];
                    any = true;
                } else if (!pending_ref_stack_same_identity(
                               pending_out_[p], first)) {
                    same = false;
                }
            }
            if (any && !same) pending_join_conflict_[b] = true;
        }
    }

    compute_pending_lost_taint(pending_join_conflict_, pending_lost_);
    if (entry_block_ == kNpos) return;
    if (changed) return;  // baseline did not converge: no merge at all

    // --- acyclic equal-arity join slot merge pass -------------------------
    // Cyclic SCC flags were computed before the seed pass above.

    const std::vector<std::vector<PendingRef>> baseline_in = pending_in_;
    const std::vector<std::vector<PendingRef>> baseline_out = pending_out_;
    const std::vector<bool> baseline_conflict = pending_join_conflict_;

    bool merge_ok = true;
    bool merge_converged = false;
    std::vector<bool> current_lost = pending_lost_;
    for (std::size_t round = 0; round <= count; ++round) {
        compute_pending_lost_taint(pending_join_conflict_, current_lost);
        bool round_changed = false;
        for (std::size_t b = 0; b < count; ++b) {
            const bool was_merge = pending_merge_join_[b];
            const std::size_t was_arity = pending_merge_arity_[b];
            std::vector<PendingRef> in;
            std::size_t arity = 0;
            bool merge = false;
            bool conflict = false;
            if (b != entry_block_) {
                bool any = false;
                bool same = true;
                std::vector<PendingRef> first;
                std::vector<std::size_t> preds;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    preds.push_back(p);
                    if (!any) {
                        first = pending_out_[p];
                        any = true;
                    } else if (!pending_ref_stack_same_identity(
                                   pending_out_[p], first)) {
                        same = false;
                    }
                }
                if (any && same) {
                    in = first;
                } else if (any && pending_merge_eligible(b, preds,
                                                         current_lost)) {
                    const std::size_t k = pending_out_[preds.front()].size();
                    in.resize(k);
                    for (std::size_t i = 0; i < k; ++i) {
                        PendingRef ref;
                        ref.kind = PendingRef::Kind::Phi;
                        ref.block = b;
                        ref.slot = i;
                        ref.width_bits = 32;
                        std::vector<std::size_t> origins;
                        for (const std::size_t p : preds) {
                            const PendingRef& source = pending_out_[p][i];
                            if (source.kind == PendingRef::Kind::EspSlot ||
                                (source.kind == PendingRef::Kind::Phi &&
                                 source.is_addr_slot)) {
                                ref.is_addr_slot = true;
                            }
                            if (pending_is_save_like(source)) {
                                ref.save_like = true;
                            }
                            origins.insert(origins.end(),
                                           source.origins.begin(),
                                           source.origins.end());
                        }
                        std::sort(origins.begin(), origins.end());
                        origins.erase(std::unique(origins.begin(), origins.end()),
                                      origins.end());
                        ref.origins = std::move(origins);
                        in[i] = std::move(ref);
                    }
                    merge = true;
                    arity = k;
                } else if (any) {
                    conflict = true;
                }
            }
            if (in.size() > 256) {
                in.clear();
                merge = false;
                arity = 0;
            }
            if (!pending_ref_stack_same_with_origins(in, pending_in_[b])) {
                round_changed = true;
            }
            pending_in_[b] = in;  // keep Phi origins fresh even when equal
            std::vector<PendingRef> out = simulate_pending(b, pending_in_[b]);
            if (out.size() > 256) out.clear();
            if (!pending_ref_stack_same_with_origins(out, pending_out_[b])) {
                round_changed = true;
            }
            pending_out_[b] = out;
            if (merge != was_merge || arity != was_arity) round_changed = true;
            pending_merge_join_[b] = merge;
            pending_merge_arity_[b] = arity;
            if (conflict != pending_join_conflict_[b]) {
                pending_join_conflict_[b] = conflict;
                round_changed = true;
            }
        }
        if (!round_changed) {
            merge_converged = true;
            break;
        }
    }
    if (!merge_converged) merge_ok = false;

    if (merge_ok) {
        compute_pending_lost_taint(pending_join_conflict_, pending_lost_);
        for (std::size_t b = 0; b < count; ++b) {
            if (!pending_merge_join_[b]) continue;
            if (pending_lost_[b]) merge_ok = false;
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (simulate_pending_lost(p, pending_lost_[p])) {
                    merge_ok = false;
                }
            }
        }
    }
    if (!merge_ok) {
        // Fail closed: restore the exact baseline and drop every Phi.
        pending_in_ = baseline_in;
        pending_out_ = baseline_out;
        pending_join_conflict_ = baseline_conflict;
        pending_merge_join_.assign(count, false);
        pending_merge_arity_.assign(count, 0);
        compute_pending_lost_taint(pending_join_conflict_, pending_lost_);
    }
}

void Lowerer::emit_manual_marker(std::string& code, guest_ea ea,
                                 const std::string& mnemonic,
                                 Reason reason) const {
    code += kIndent +
            "// " + comment_safe("MANUAL @" + detail::format_ea_upper(ea) + " " + mnemonic +
                                 ": " + reason_name(reason)) +
            "\n";
}

void Lowerer::emit_manual_trap(std::string& code, guest_ea spot_ea,
                               const std::string& mnemonic,
                               Reason reason) const {
    // The trap text is C++ too: apply the same forbidden-identifier filter as
    // comments so no banned token leaks into the generated source.
    code += kIndent + "rt::manual_trap(" + detail::format_u32_literal(in_.entry_ea) + ", " +
            detail::format_u32_literal(spot_ea) + ", " +
            cpp_string_literal(comment_safe(mnemonic)) + ", " +
            cpp_string_literal(comment_safe(reason_name(reason))) + ");\n";
}

void Lowerer::emit_push_snapshot(std::size_t index, const std::string& value,
                                 std::string& code) {
    if (index >= push_needed_.size() || !push_needed_[index]) return;
    if (index >= insn_push_temp_.size() || insn_push_temp_[index] == kNpos) {
        return;
    }
    const std::string name = "p" + std::to_string(insn_push_temp_[index]);
    if (push_cross_[index]) {
        code += kIndent + name + " = " + value + ";\n";
    } else {
        code += kIndent + "std::uint32_t " + name + " = " + value + ";\n";
    }
}

bool Lowerer::direct_caller_cleanup_call(
    std::size_t index, const std::vector<PendingRef>& pending) const {
    if (index >= insns_.size() || index >= states_.size()) return false;
    if (states_[index].manual_pre) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call || insn.branch != BranchKind::Direct ||
        !insn.branch_target.has_value()) {
        return false;
    }
    const CallGate gate =
        evaluate_call_gate(index, *insn.branch_target, pending.size(),
                           pending_ref_all_32(pending),
                           non_save_pending_count(pending));
    if (gate.kind != CallGate::Kind::LiveTyped ||
        gate.target.abi == nullptr) {
        return false;
    }
    const abi::BodyAbiResolution& abi = *gate.target.abi;
    if (abi.cleanup != abi::CleanupOwner::Caller) return false;
    // Zero-slot noreturn caller-cleanup calls must not keep older retired
    // cleanup slots alive (matches direct_pending_effect's !abi.no_ret gate).
    if (abi.no_ret && gate.slots == 0 && pending.empty()) return false;
    // These cases downgrade the call to a manual call during emission.
    if (resolution_st0_inputs(abi) != 0) return false;
    // A variadic minimum-fixed-arity call can land here with pending < slots:
    // the fixed prefix it does own keeps its caller-cleanup pop slots.
    if (pending.size() > gate.slots) return false;
    for (const PendingRef& ref : pending) {
        if (ref.kind == PendingRef::Kind::Push) {
            const std::size_t p = ref.push_index;
            if (p >= insns_.size() || insns_[p].op != Op::Push) return false;
            if (states_[p].structural || states_[p].manual_pre) return false;
            if (push_width_at(p) != 32) return false;
        } else if (ref.kind == PendingRef::Kind::Phi) {
            if (ref.is_addr_slot || ref.width_bits != 32) return false;
            if (ref.block >= blocks_.size() || ref.slot == kNpos) {
                return false;
            }
            if (ref.block >= pending_merge_join_.size() ||
                !pending_merge_join_[ref.block] ||
                ref.block >= pending_merge_arity_.size() ||
                ref.slot >= pending_merge_arity_[ref.block]) {
                return false;
            }
            if (ref.block >= pending_in_.size() ||
                ref.slot >= pending_in_[ref.block].size() ||
                pending_in_[ref.block][ref.slot].kind !=
                    PendingRef::Kind::Phi) {
                return false;
            }
        } else if (ref.kind == PendingRef::Kind::Reuse) {
            if (ref.is_addr_slot || ref.width_bits != 32 ||
                ref.reuse_index == kNpos || ref.reuse_index >= insns_.size() ||
                states_[ref.reuse_index].manual_pre) {
                return false;
            }
        } else if (ref.kind == PendingRef::Kind::EspSlot ||
                   ref.kind == PendingRef::Kind::Reserve) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool Lowerer::indirect_caller_cleanup_call(std::size_t index,
                                           const IndirectPlan& plan) const {
    if (index >= insns_.size() || index >= states_.size()) return false;
    if (states_[index].manual_pre) return false;
    if (!plan.live || plan.has_override) return false;
    if (plan.target_resolution != TargetResolution::GroupFunction ||
        !plan.target_abi_usable ||
        plan.abi_source != TargetAbiSource::GroupAbi) {
        return false;
    }
    if (in_.index == nullptr) return false;
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), plan.resolved_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != plan.resolved_ea || it->label_only ||
        it->abi == nullptr) {
        return false;
    }
    const abi::BodyAbiResolution& abi = *it->abi;
    if (!call_gate_reliable(abi)) return false;
    if (abi.cleanup != abi::CleanupOwner::Caller) return false;
    if (abi.ret_imm_bytes != 0) return false;
    if (resolution_st0_inputs(abi) != 0) return false;
    if (effective_return_kind(abi.return_kind) == abi::ReturnKind::Double) {
        return false;
    }
    return true;
}

void Lowerer::compute_push_usage() {
    const std::size_t count = insns_.size();
    push_needed_.assign(count, false);
    push_cross_.assign(count, false);
    insn_push_temp_.assign(count, kNpos);
    caller_cleanup_push_.assign(count, kNpos);
    caller_cleanup_phi_.assign(count, {});
    caller_cleanup_discard_.assign(count, false);
    esp_cleanup_ok_.assign(count, false);
    esp_pending_take_.assign(count, 0);
    retired_reuse_lanes_.assign(count, 0);
    push_counter_ = 0;
    if (pending_in_.size() != blocks_.size()) return;

    const auto mark_needed = [&](const PendingRef& ref) {
        for (const std::size_t o : ref.origins) {
            if (o < push_needed_.size()) push_needed_[o] = true;
        }
    };
    // Every origin of a merged Phi slot must be materialized so the
    // predecessor edge assignment can write `pj = pN`.
    for (const auto& list : pending_in_) {
        for (const PendingRef& ref : list) {
            if (ref.kind == PendingRef::Kind::Phi) mark_needed(ref);
        }
    }
    for (const auto& list : pending_out_) {
        for (const PendingRef& ref : list) {
            if (ref.kind == PendingRef::Kind::Phi) mark_needed(ref);
        }
    }

    // ---- caller-cleanup slots across blocks -------------------------------
    // A live direct caller-cleanup call leaves its consumed argument slots on
    // the guest stack until a later plain `add esp` / `pop r32`.  Those slots
    // cross basic-block boundaries, so run a small forward dataflow over the
    // CFG.  `cleanup_in[b]` is the join of every reachable predecessor's
    // cleanup_out: the slot count must agree; the source push may differ and
    // becomes an ambiguous slot (usable only as a proven-dead discard).  Any
    // count mismatch yields the empty stack (fail closed).
    std::vector<std::vector<CleanupSlot>> cleanup_in(count);
    std::vector<std::vector<CleanupSlot>> cleanup_out(count);
    // The consumed top `plan.stack_args` pushes of a target-resolved
    // caller-cleanup indirect call become cleanup slots, mirroring the
    // direct caller-cleanup path. Only concrete 32-bit Push refs can be
    // materialized as cleanup slots; anything else fails closed.
    const auto indirect_cleanup_slots =
        [&](std::size_t index, const IndirectPlan& plan,
            const std::vector<PendingRef>& pending) {
            if (!indirect_caller_cleanup_call(index, plan)) return false;
            // Only an exact pending stack match can turn the argument pushes
            // into caller-cleanup slots. Surplus pending pushes below them
            // are downgraded to manual by the planner; mixing pending and
            // cleanup would make a later pop read the wrong stack slot.
            if (pending.size() != plan.stack_args) return false;
            for (std::size_t k = 0; k < plan.stack_args; ++k) {
                const PendingRef& ref = pending[pending.size() - 1 - k];
                if (ref.kind != PendingRef::Kind::Push) return false;
                const std::size_t p = ref.push_index;
                if (p >= insns_.size() || insns_[p].op != Op::Push) {
                    return false;
                }
                if (states_[p].structural || states_[p].manual_pre) {
                    return false;
                }
                if (push_width_at(p) != 32) return false;
            }
            return true;
        };
    // Call-site-inferred live indirect plans (AutoInferred / CallSiteInfer)
    // do not prove a caller-cleanup ABI, but their consumed argument pushes
    // stay on the guest stack in the common cdecl shape.  Keep them as
    // tentative cleanup slots: they may only be consumed by a volatile
    // register pop (eax/ecx/edx), binding the original push snapshot when it
    // is concrete and falling back to a proven-dead discard otherwise.
    const auto indirect_tentative_cleanup =
        [&](std::size_t index, const IndirectPlan& plan) {
            if (index >= insns_.size() || index >= states_.size()) {
                return false;
            }
            if (states_[index].manual_pre) return false;
            if (!plan.live || plan.has_override) return false;
            if (plan.status != IndirectStatus::AutoInferred) return false;
            if (plan.abi_source != TargetAbiSource::CallSiteInfer) {
                return false;
            }
            return true;
        };
    const auto append_tentative_cleanup =
        [&](const std::vector<PendingRef>& pending, std::size_t take,
            std::vector<CleanupSlot>& cleanup) {
            if (take == 0) return;
            const std::size_t first = pending.size() - take;
            for (std::size_t k = first; k < pending.size(); ++k) {
                const PendingRef& ref = pending[k];
                CleanupSlot slot;
                slot.tentative = true;
                if (ref.kind == PendingRef::Kind::Push &&
                    ref.push_index < insns_.size() &&
                    insns_[ref.push_index].op == Op::Push &&
                    !states_[ref.push_index].structural &&
                    !states_[ref.push_index].manual_pre &&
                    push_width_at(ref.push_index) == 32) {
                    slot.push_index = ref.push_index;
                } else {
                    slot.push_index = kNpos;
                    slot.ambiguous = true;
                }
                cleanup.push_back(slot);
            }
        };
    // A plain r32 pop consumes the top cleanup slot only for a volatile
    // register (eax/ecx/edx).  Callee-saved restore pops (ebx/esi/edi/ebp)
    // must never be paired with a cleanup slot.
    const auto consume_cleanup_pop =
        [&](std::size_t index, const DecodedInsn& insn,
            std::vector<CleanupSlot>& cleanup, bool record) {
            if (cleanup.empty()) return;
            u8 reg = 0xFF;
            if (!is_plain_r32_pop(insn, &reg) || reg > 2) return;
            const CleanupSlot slot = cleanup.back();
            const bool concrete = !slot.incoming && !slot.ambiguous &&
                                  slot.push_index != kNpos;
            if (concrete) {
                cleanup.pop_back();
                if (record) {
                    caller_cleanup_push_[index] = slot.push_index;
                    push_needed_[slot.push_index] = true;
                }
                return;
            }
            const bool concrete_phi = !slot.incoming && !slot.ambiguous &&
                                      !slot.tentative &&
                                      slot.phi_block != kNpos &&
                                      slot.phi_slot != kNpos;
            if (concrete_phi) {
                cleanup.pop_back();
                if (record) {
                    caller_cleanup_phi_[index] = {slot.phi_block,
                                                  slot.phi_slot};
                }
                return;
            }
            if (register_dead_after(index, reg)) {
                cleanup.pop_back();
                if (record) caller_cleanup_discard_[index] = true;
            }
        };
    // `add esp, imm` first removes pending slots, then older cleanup slots.
    // Returns false when the adjustment cannot be covered by tracked slots;
    // the caller must then clear both stacks (fail closed).
    const auto consume_add_esp =
        [&](const DecodedInsn& insn, std::vector<PendingRef>& pending,
            std::vector<CleanupSlot>& cleanup,
            std::size_t* tentative_top_words, std::size_t* pending_take) {
            std::size_t words = 0;
            if (!plain_add_esp_cleanup_delta(insn, &words)) return false;
            if (tentative_top_words != nullptr && *tentative_top_words > 0) {
                const std::size_t cleanup_first = std::min(
                    {words, *tentative_top_words, cleanup.size()});
                cleanup.resize(cleanup.size() - cleanup_first);
                *tentative_top_words -= cleanup_first;
                words -= cleanup_first;
                if (words == 0) {
                    if (pending_take != nullptr) *pending_take = 0;
                    return true;
                }
            }
            const std::size_t total_pending = pending.size();
            std::size_t take = words;
            if (take < total_pending) {
                if (!try_pop_pending_words(pending, take)) return false;
                if (pending_take != nullptr) *pending_take = take;
                return true;
            }
            take = total_pending;
            if (take > 0 &&
                !try_pop_pending_words(pending, take)) {
                return false;
            }
            const std::size_t remaining = words - take;
            if (remaining > cleanup.size()) return false;
            cleanup.resize(cleanup.size() - remaining);
            if (pending_take != nullptr) *pending_take = take;
            return true;
        };
    // A same-block write of the top residual caller-cleanup slot (the slot at
    // the current ESP) reactivates it as an active pending argument. The
    // retired stack is contiguous from the current ESP, so only a write whose
    // dword offset equals the active pending depth can be materialized; deeper
    // holes are left retired and keep failing closed. Unwritten residual slots
    // never become pending/surplus arguments.
    const auto reactivate_retired_slots =
        [&](std::size_t index, std::vector<PendingRef>& pending,
            std::vector<CleanupSlot>& cleanup, bool record) {
            if (index >= states_.size() || states_[index].manual_pre) return;
            const DecodedInsn& insn = insns_[index];
            for (u8 k = 0; k < insn.operand_count; ++k) {
                const Operand& operand = insn.operands[k];
                u8 width = 0;
                if (!esp_relative_pending_write_shape(insn, operand, &width)) {
                    continue;
                }
                const MemOperand& mem = operand.mem;
                const std::size_t off =
                    static_cast<std::size_t>(mem.disp / 4);
                const std::size_t lanes = width == 64 ? 2u : 1u;
                if (off < pending.size()) continue;
                const std::size_t needed = off + lanes - pending.size();
                if (needed == 0 || needed > 255 || cleanup.size() < needed) {
                    continue;
                }
                bool ok = true;
                for (std::size_t q = 0; q < needed; ++q) {
                    const CleanupSlot& slot =
                        cleanup[cleanup.size() - 1 - q];
                    if (slot.ambiguous || slot.tentative || !slot.direct ||
                        (slot.push_index == kNpos && !slot.esp_slot)) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) continue;
                cleanup.resize(cleanup.size() - needed);
                for (std::size_t q = 0; q < needed; ++q) {
                    pending.insert(
                        pending.begin() + static_cast<std::ptrdiff_t>(q),
                        pending_ref_from_reuse(index, needed - 1 - q));
                }
                if (record && index < retired_reuse_lanes_.size()) {
                    retired_reuse_lanes_[index] =
                        static_cast<u8>(needed);
                }
            }
        };
    if (entry_block_ != kNpos) {
        const auto cleanup_equal = [](const std::vector<CleanupSlot>& a,
                                      const std::vector<CleanupSlot>& b) {
            return cleanup_stack_same(a, b);
        };
        const auto cleanup_join = [&](std::size_t b) {
            std::vector<CleanupSlot> in;
            if (b == entry_block_) return in;
            bool any = false;
            std::size_t size = 0;
            for (const std::size_t p : block_preds_[b]) {
                if (p >= count || !blocks_[p].reachable) continue;
                if (!any) {
                    size = cleanup_out[p].size();
                    any = true;
                } else if (cleanup_out[p].size() != size) {
                    return in;  // unbalanced predecessors: fail closed
                }
            }
            if (!any || size > 256) return in;
            in.resize(size);
            for (std::size_t k = 0; k < size; ++k) {
                bool ambiguous = false;
                bool tentative = false;
                bool direct = true;
                std::size_t source = kNpos;
                bool first = true;
                for (const std::size_t p : block_preds_[b]) {
                    if (p >= count || !blocks_[p].reachable) continue;
                    const CleanupSlot& slot = cleanup_out[p][k];
                    if (slot.ambiguous || slot.push_index == kNpos) {
                        ambiguous = true;
                    }
                    if (slot.tentative) tentative = true;
                    if (!slot.direct) direct = false;
                    if (first) {
                        source = slot.push_index;
                        first = false;
                    } else if (slot.push_index != source) {
                        ambiguous = true;
                    }
                }
                CleanupSlot slot;
                slot.push_index = ambiguous ? kNpos : source;
                slot.ambiguous = ambiguous;
                slot.incoming = true;
                slot.tentative = tentative;
                slot.direct = !ambiguous && direct;
                in[k] = slot;
            }
            return in;
        };
        esp_alloc_in_.assign(count, {});
        esp_alloc_out_.assign(count, {});
        // Simulate one block's pending/cleanup evolution. This mirrors the
        // emission-time pass below but records no side effects.
        const auto simulate_cleanup =
            [&](std::size_t b,
                const std::vector<CleanupSlot>& in) {
                std::vector<CleanupSlot> cleanup = in;
                std::vector<PendingRef> pending = pending_in_[b];
                std::vector<ActiveEspAlloc> esp_in;
                if (b != entry_block_) {
                    bool any = false;
                    bool same = true;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable) continue;
                        if (!any) {
                            esp_in = esp_alloc_out_[p];
                            any = true;
                        } else if (esp_alloc_out_[p] != esp_in) {
                            same = false;
                            break;
                        }
                    }
                    if (!any || !same) esp_in.clear();
                }
                esp_alloc_in_[b] = esp_in;
                std::vector<ActiveEspAlloc> active_esp_allocs = esp_in;
                std::size_t tentative_top_words = 0;
                for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                     ++i) {
                    if (states_[i].structural) {
                        const auto sub_it = esp_slot_by_sub_.find(i);
                        if (sub_it != esp_slot_by_sub_.end()) {
                            append_esp_slot_refs(pending, sub_it->second);
                            tentative_top_words = 0;
                        } else if (states_[i].clears_pending) {
                            std::size_t take = 0;
                            if (!consume_add_esp(insns_[i], pending, cleanup,
                                                 &tentative_top_words,
                                                 &take)) {
                                pending.clear();
                                cleanup.clear();
                                tentative_top_words = 0;
                            }
                        }
                        if (states_[i].reserve_slots > 0) {
                            append_reserve_refs(pending, i);
                            tentative_top_words = 0;
                        }
                        continue;
                    }
                    reactivate_retired_slots(i, pending, cleanup, false);
                    const DecodedInsn& insn = insns_[i];
                    if (insn.op == Op::Push) {
                        pending.push_back(pending_ref_from_push(i));
                        tentative_top_words = 0;
                        if (!active_esp_allocs.empty()) {
                            ++active_esp_allocs.back().push_after;
                        }
                        continue;
                    }
                    if (insn.op == Op::Pop) {
                        if (!active_esp_allocs.empty()) {
                            if (active_esp_allocs.back().push_after > 0) {
                                --active_esp_allocs.back().push_after;
                            } else {
                                active_esp_allocs.clear();
                            }
                        }
                        if (states_[i].manual_pre) {
                            cleanup.clear();
                            tentative_top_words = 0;
                            continue;
                        }
                        if (!pending.empty()) {
                            if (!pending.back().is_addr_slot) {
                                pending.pop_back();
                            }
                            continue;
                        }
                        const std::size_t before = cleanup.size();
                        consume_cleanup_pop(i, insn, cleanup, false);
                        if (cleanup.size() < before &&
                            tentative_top_words > 0) {
                            --tentative_top_words;
                        }
                        continue;
                    }
                    if (states_[i].manual_pre) {
                        cleanup.clear();
                        tentative_top_words = 0;
                    }
                    if (insn.op == Op::Call) {
                        if (insn.branch != BranchKind::Direct) {
                            const IndirectPlan plan =
                                i < indirect_plans_.size()
                                    ? indirect_plans_[i]
                                    : IndirectPlan{};
                            if (!plan.live) {
                                cleanup.clear();
                                pending.clear();
                                tentative_top_words = 0;
                                continue;
                            }
                            const std::size_t take = std::min<std::size_t>(
                                plan.stack_args, pending.size());
                            if (indirect_varargs_keep_all(plan, pending)) {
                                // save-like prefix below the varargs window:
                                // KeepAll; the following add esp owns it.
                                tentative_top_words = 0;
                                continue;
                            }
                            if (indirect_cleanup_slots(i, plan, pending)) {
                                for (std::size_t k = pending.size() - take;
                                     k < pending.size(); ++k) {
                                    CleanupSlot slot;
                                    slot.push_index = pending[k].push_index;
                                    cleanup.push_back(slot);
                                }
                                tentative_top_words = 0;
                            } else if (indirect_tentative_cleanup(i, plan)) {
                                append_tentative_cleanup(pending, take,
                                                         cleanup);
                                tentative_top_words += take;
                            } else {
                                tentative_top_words = 0;
                            }
                            for (std::size_t k = 0; k < take; ++k) {
                                pending.pop_back();
                            }
                            continue;
                        }
                        CallGate gate;
                        if (!states_[i].manual_pre) {
                            const guest_ea target =
                                insn.branch_target ? *insn.branch_target : 0;
                            if (!active_esp_allocs.empty()) {
                                const TargetInfo tinfo = resolve_target(target);
                                std::size_t need_stack = 0;
                                bool has_need = false;
                                if (tinfo.kind == TargetKind::Typed &&
                                    tinfo.abi != nullptr) {
                                    need_stack = tinfo.abi->stack_offsets.size();
                                    has_need = true;
                                } else if (tinfo.kind == TargetKind::Import) {
                                    if (const EmitImportContract* c =
                                            find_import_contract(tinfo.slot_ea)) {
                                        need_stack = c->stack_slots;
                                        has_need = true;
                                    }
                                }
                                if (has_need && need_stack <= pending.size()) {
                                    if (need_stack <=
                                        active_esp_allocs.back().push_after) {
                                        active_esp_allocs.back().push_after -=
                                            need_stack;
                                    } else {
                                        active_esp_allocs.clear();
                                    }
                                } else if (has_need &&
                                           need_stack > pending.size()) {
                                    std::size_t total = pending.size();
                                    std::size_t cum_push = 0;
                                    std::size_t start = active_esp_allocs.size();
                                    std::vector<CallEspSlotFeed> feeds_rev;
                                    for (std::size_t j =
                                             active_esp_allocs.size();
                                         j-- > 0;) {
                                        cum_push +=
                                            active_esp_allocs[j].push_after;
                                        const std::size_t words =
                                            esp_slot_allocs_
                                                [active_esp_allocs[j].alloc_index]
                                                    .bytes /
                                            4;
                                        total += words;
                                        feeds_rev.push_back(
                                            {active_esp_allocs[j].alloc_index,
                                             cum_push});
                                        if (total >= need_stack) {
                                            start = j;
                                            break;
                                        }
                                    }
                                    if (total == need_stack) {
                                        std::vector<CallEspSlotFeed> feeds(
                                            feeds_rev.rbegin(),
                                            feeds_rev.rend());
                                        for (const CallEspSlotFeed& f : feeds) {
                                            const std::size_t words =
                                                esp_slot_allocs_[f.alloc_index]
                                                    .bytes /
                                                4;
                                            const std::size_t insert_pos =
                                                pending.size() -
                                                std::min(f.push_after_sub,
                                                         pending.size());
                                            PendingRef ref;
                                            ref.push_index =
                                                esp_slot_allocs_[f.alloc_index]
                                                    .sub_index;
                                            ref.width_bits = 32;
                                            std::vector<PendingRef> extra(
                                                words, ref);
                                            pending.insert(
                                                pending.begin() +
                                                    static_cast<std::ptrdiff_t>(
                                                        insert_pos),
                                                extra.begin(), extra.end());
                                        }
                                        call_esp_slot_feed_[i] =
                                            std::move(feeds);
                                        active_esp_allocs.resize(start);
                                    } else {
                                        active_esp_allocs.clear();
                                    }
                                } else {
                                    active_esp_allocs.clear();
                                }
                            }
                            gate = evaluate_call_gate(
                                i, target, pending.size(),
                                pending_ref_all_32(pending),
                                non_save_pending_count(pending));
                        } else {
                            active_esp_allocs.clear();
                        }
                        const DirectPendingEffect effect =
                            direct_pending_effect(i, gate, pending.size());
                        if (effect == DirectPendingEffect::PopSlots) {
                            if (!try_pop_pending_words(pending, gate.slots)) {
                                pending.clear();
                                cleanup.clear();
                            }
                        } else if (effect == DirectPendingEffect::KeepAll) {
                            // Surplus caller-cleanup / zero-slot callee /
                            // zero-slot caller-cleanup: both stacks stay
                            // unchanged (including tentative_top_words).
                        } else {
                            tentative_top_words = 0;
                            if (direct_caller_cleanup_call(i, pending)) {
                                for (const PendingRef& ref : pending) {
                                    CleanupSlot slot;
                                    if (ref.kind == PendingRef::Kind::Phi) {
                                        slot.phi_block = ref.block;
                                        slot.phi_slot = ref.slot;
                                    } else if (ref.kind ==
                                               PendingRef::Kind::Push) {
                                        slot.push_index = ref.push_index;
                                    } else {
                                        slot.esp_slot = true;
                                    }
                                    slot.direct = true;
                                    cleanup.push_back(slot);
                                }
                            } else {
                                cleanup.clear();
                            }
                            pending.clear();
                        }
                        continue;
                    }
                    if (insn.op == Op::Jmp) {
                        if (insn.branch == BranchKind::Direct &&
                            insn.branch_target &&
                            block_for_start(*insn.branch_target) != kNpos) {
                            continue;  // internal goto: stack state carries
                        }
                        cleanup.clear();
                        pending.clear();
                        continue;
                    }
                    if (insn.op == Op::Jcc) continue;  // both edges carry it
                    if (insn.op == Op::Ret) {
                        cleanup.clear();
                        continue;
                    }
                }
                if (cleanup.size() > 256) cleanup.clear();
                esp_alloc_out_[b] = active_esp_allocs;
                return cleanup;
            };
        bool cleanup_changed = true;
        std::size_t cleanup_iterations = 0;
        const std::size_t cleanup_limit = count * 4u + 16u;
        while (cleanup_changed && cleanup_iterations++ < cleanup_limit) {
            cleanup_changed = false;
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                if (!blocks_[b].reachable) continue;
                std::vector<CleanupSlot> in = cleanup_join(b);
                if (!cleanup_equal(in, cleanup_in[b])) {
                    cleanup_in[b] = in;
                    cleanup_changed = true;
                }
                std::vector<CleanupSlot> out =
                    simulate_cleanup(b, cleanup_in[b]);
                if (!cleanup_equal(out, cleanup_out[b])) {
                    cleanup_out[b] = out;
                    cleanup_changed = true;
                }
            }
        }
        if (cleanup_changed) {
            // No fixed point: fail closed, no cross-block cleanup survives.
            cleanup_in.assign(count, {});
            cleanup_out.assign(count, {});
        }
    }

    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        std::vector<PendingRef> pending = pending_in_[b];
        // Caller-cleanup slots, bottom (first push) to top (first pop).
        // Incoming slots were joined from all reachable predecessors; local
        // ones are created below by a live direct caller-cleanup call.
        std::vector<CleanupSlot> cleanup;
        std::size_t tentative_top_words = 0;
        if (b < cleanup_in.size()) {
            cleanup = cleanup_in[b];
            for (CleanupSlot& slot : cleanup) slot.incoming = true;
        }
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            if (states_[i].structural) {
                if (states_[i].clears_pending) {
                    std::size_t take = 0;
                    if (consume_add_esp(insns_[i], pending, cleanup,
                                        &tentative_top_words, &take)) {
                        esp_cleanup_ok_[i] = true;
                        esp_pending_take_[i] = take;
                    } else {
                        pending.clear();
                        cleanup.clear();
                        tentative_top_words = 0;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    append_reserve_refs(pending, i);
                    tentative_top_words = 0;
                }
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    append_esp_slot_refs(pending, esp_it->second);
                    tentative_top_words = 0;
                }
                continue;
            }
            reactivate_retired_slots(i, pending, cleanup, true);
            const DecodedInsn& insn = insns_[i];
            if (!states_[i].manual_pre) {
                std::vector<std::size_t> alias_indices;
                esp_alias_pending_ref_indices(insn, i, pending,
                                              &alias_indices);
                for (const std::size_t alias : alias_indices) {
                    if (alias < pending.size()) {
                        mark_needed(pending[alias]);
                    }
                }
            }
            if (insn.op == Op::Push) {
                pending.push_back(pending_ref_from_push(i));
                tentative_top_words = 0;
                continue;
            }
            if (insn.op == Op::Pop) {
                // P1.9: manual non-call pops keep pending.
                if (states_[i].manual_pre) {
                    cleanup.clear();
                    tentative_top_words = 0;
                    continue;
                }
                if (!pending.empty()) {
                    mark_needed(pending.back());
                    pending.pop_back();
                    continue;
                }
                // A live direct caller-cleanup call leaves its consumed
                // stack slots in the pending order; each following plain
                // `pop r32` takes one from the top.
                const std::size_t before = cleanup.size();
                consume_cleanup_pop(i, insn, cleanup, true);
                if (cleanup.size() < before && tentative_top_words > 0) {
                    --tentative_top_words;
                }
                continue;
            }
            if (states_[i].manual_pre) {
                cleanup.clear();
                tentative_top_words = 0;
            }
            if (insn.op == Op::Call) {
                if (insn.branch != BranchKind::Direct) {
                    const IndirectPlan plan =
                        i < indirect_plans_.size() ? indirect_plans_[i]
                                                   : IndirectPlan{};
                    if (plan.live) {
                        const std::size_t take =
                            std::min<std::size_t>(plan.stack_args, pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            mark_needed(pending[pending.size() - 1 - k]);
                        }
                        if (indirect_varargs_keep_all(plan, pending)) {
                            // KeepAll: the argument window stays pending for
                            // the caller's following add esp.
                            tentative_top_words = 0;
                            continue;
                        }
                        if (indirect_cleanup_slots(i, plan, pending)) {
                            for (std::size_t k = pending.size() - take;
                                 k < pending.size(); ++k) {
                                CleanupSlot slot;
                                slot.push_index = pending[k].push_index;
                                cleanup.push_back(slot);
                            }
                            tentative_top_words = 0;
                        } else if (indirect_tentative_cleanup(i, plan)) {
                            append_tentative_cleanup(pending, take, cleanup);
                            tentative_top_words += take;
                        } else {
                            tentative_top_words = 0;
                        }
                        for (std::size_t k = 0; k < take; ++k) {
                            pending.pop_back();
                        }
                    } else {
                        cleanup.clear();
                        pending.clear();
                        tentative_top_words = 0;
                    }
                    continue;
                }
                CallGate gate;
                if (!states_[i].manual_pre) {
                    const guest_ea target =
                        insn.branch_target ? *insn.branch_target : 0;
                    gate = evaluate_call_gate(
                        i, target, pending.size(),
                        pending_ref_all_32(pending),
                        non_save_pending_count(pending));
                    if (gate.kind == CallGate::Kind::LiveImport) {
                        for (const PendingRef& p : pending) {
                            mark_needed(p);
                        }
                    } else if (gate.kind == CallGate::Kind::LiveTyped) {
                        const std::size_t take =
                            (gate.target.abi != nullptr &&
                             gate.target.abi->varargs_min_fixed_slots != 0)
                                ? pending.size()
                                : std::min<std::size_t>(gate.slots,
                                                        pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            mark_needed(pending[pending.size() - 1 - k]);
                        }
                    }
                }
                const DirectPendingEffect effect =
                    direct_pending_effect(i, gate, pending.size());
                if (effect == DirectPendingEffect::PopSlots) {
                    if (!try_pop_pending_words(pending, gate.slots)) {
                        pending.clear();
                        cleanup.clear();
                    }
                } else if (effect == DirectPendingEffect::KeepAll) {
                    // keep both stacks (including tentative_top_words)
                } else {
                    tentative_top_words = 0;
                    if (direct_caller_cleanup_call(i, pending)) {
                        for (const PendingRef& ref : pending) {
                            CleanupSlot slot;
                            if (ref.kind == PendingRef::Kind::Phi) {
                                slot.phi_block = ref.block;
                                slot.phi_slot = ref.slot;
                            } else if (ref.kind ==
                                       PendingRef::Kind::Push) {
                                slot.push_index = ref.push_index;
                            } else {
                                slot.esp_slot = true;
                            }
                            slot.direct = true;
                            cleanup.push_back(slot);
                        }
                    } else {
                        cleanup.clear();
                    }
                    pending.clear();
                }
                continue;
            }
            if (insn.op == Op::Jmp) {
                if (insn.branch == BranchKind::Direct && insn.branch_target &&
                    block_for_start(*insn.branch_target) != kNpos) {
                    continue;  // internal goto; pending may propagate
                }
                cleanup.clear();
                if (insn.branch != BranchKind::Direct &&
                    i < tail_jump_plans_.size() &&
                    tail_jump_plans_[i].live) {
                    IndirectTailJumpPlan& plan = tail_jump_plans_[i];
                    if (plan.consumes_pending) {
                        bool ok = pending.size() == plan.stack_args;
                        if (ok) {
                            for (const PendingRef& p : pending) {
                                if (pending_width(p) != 32) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if (ok) {
                            for (const PendingRef& p : pending) {
                                mark_needed(p);
                            }
                        } else {
                            plan.live = false;
                            plan.consumes_pending = false;
                            plan.detail =
                                "pending stack args changed before emission";
                        }
                    } else if (!pending.empty()) {
                        plan.live = false;
                        plan.detail = "unexpected pending stack args";
                    }
                }
                if (insn.branch == BranchKind::Direct && insn.branch_target) {
                    const CallGate gate = evaluate_call_gate(
                        i, *insn.branch_target, pending.size(),
                        pending_ref_all_32(pending),
                        non_save_pending_count(pending));
                    if (gate.kind == CallGate::Kind::LiveImport) {
                        for (const PendingRef& p : pending) {
                            mark_needed(p);
                        }
                    } else if (gate.kind == CallGate::Kind::LiveTyped) {
                        const std::size_t take =
                            (gate.target.abi != nullptr &&
                             gate.target.abi->varargs_min_fixed_slots != 0)
                                ? pending.size()
                                : std::min<std::size_t>(gate.slots,
                                                        pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            mark_needed(pending[pending.size() - 1 - k]);
                        }
                    }
                }
                pending.clear();
                continue;
            }
            if (insn.op == Op::Jcc) {
                continue;  // stack state is the same on both successors
            }
            if (insn.op == Op::Ret) {
                cleanup.clear();
                continue;
            }
        }
    }

    std::vector<bool> in_pending_in(count, false);
    for (const auto& list : pending_in_) {
        for (const PendingRef& ref : list) {
            for (const std::size_t o : ref.origins) {
                if (o < in_pending_in.size()) in_pending_in[o] = true;
            }
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!push_needed_[i]) continue;
        push_cross_[i] = in_pending_in[i];
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (insns_[i].op != Op::Push || states_[i].structural) continue;
        if (!push_needed_[i]) continue;
        insn_push_temp_[i] = push_counter_++;
    }
}

// True when every path after `index` reaches a full 32-bit write of `reg`, a
// normal return that does not return it, or a noreturn trap before reading
// it. The walk follows the emitted CFG and models the same effects as the
// generated C++: structural instructions emit no value reads (a save pop
// writes zero), and a call is deliberately treated as fail-closed because a
// call's register arguments / clobbers depend on its gate.
bool Lowerer::register_dead_after(std::size_t index, u8 reg) const {
    if (reg >= 8 || index >= insns_.size() ||
        insn_block_.size() != insns_.size()) {
        return false;
    }
    const std::size_t block = insn_block_[index];
    if (block >= blocks_.size()) return false;
    const u8 bit = static_cast<u8>(1u << reg);
    std::vector<char> visited(insns_.size(), 0);
    std::vector<std::size_t> work;
    const auto enqueue_successors = [&](std::size_t b) -> bool {
        if (b >= blocks_.size()) return false;
        bool any = false;
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= blocks_.size() || !blocks_[succ].reachable) continue;
            if (blocks_[succ].begin >= blocks_[succ].end) continue;
            work.push_back(blocks_[succ].begin);
            any = true;
        }
        return any;
    };
    const auto enqueue_after = [&](std::size_t i) -> bool {
        const std::size_t b = insn_block_[i];
        if (b >= blocks_.size()) return false;
        if (i + 1 < blocks_[b].end) {
            work.push_back(i + 1);
            return true;
        }
        return enqueue_successors(b);
    };
    if (index + 1 < blocks_[block].end) {
        work.push_back(index + 1);
    } else if (!enqueue_successors(block)) {
        return false;
    }
    while (!work.empty()) {
        const std::size_t i = work.back();
        work.pop_back();
        if (i >= insns_.size() || visited[i]) continue;
        visited[i] = 1;
        const DecodedInsn& insn = insns_[i];
        if (states_[i].structural_noop) {
            if (!enqueue_after(i)) return false;
            continue;
        }
        if (states_[i].structural) {
            if (states_[i].save_pop && states_[i].save_pop_reg == reg) {
                continue;  // emitted as a full zero write of the save reg
            }
            if (!enqueue_after(i)) return false;
            continue;
        }
        if (states_[i].manual_pre) return false;
        if (insn.op == Op::Jcc) {
            // A block-tail Jcc with no decoded fallthrough still reaches
            // emit_fallthrough(), which emits an implicit return of the
            // caller's return register(s) (eax, or edx:eax for U64). The CFG
            // has no successor for that path, so the visible target alone
            // cannot certify the value dead: fail closed.
            const std::size_t jcc_block = insn_block_[i];
            if (jcc_block < blocks_.size() &&
                i + 1 == blocks_[jcc_block].end &&
                fallthrough_block(jcc_block) == kNpos) {
                return false;
            }
        }
        if (insn.op == Op::Call) {
            if (insn.branch != BranchKind::Direct ||
                !insn.branch_target.has_value()) {
                return false;
            }
            const guest_ea callee_ea = *insn.branch_target;
            // Special call lowerings bypass evaluate_call_gate():
            // __alloca_probe_16 reads eax unconditionally,
            // __security_check_cookie is emitted as `(void)` and preserves
            // eax, and EH targets emit abort/return stubs.
            if (callee_ea == kAllocaProbe16Ea ||
                callee_ea == kSecurityCheckCookieEa ||
                is_divmod64_helper(callee_ea) ||
                eh_target_for_site(i) != nullptr) {
                return false;
            }
            const TargetInfo target = resolve_target(callee_ea);
            if (target.kind != TargetKind::Typed || target.abi == nullptr ||
                !call_gate_reliable(*target.abi)) {
                return false;
            }
            const abi::BodyAbiResolution& callee = *target.abi;
            // `no_ret` only means zero Op::Ret instructions (tail-call
            // thunks still return to the caller), so fail closed here.
            if (callee.no_ret) return false;
            const bool reads_reg =
                (reg == 0 && callee.eax) || (reg == 1 && callee.ecx) ||
                (reg == 2 && callee.edx) || (reg == 3 && callee.ebx) ||
                (reg == 6 && callee.esi) || (reg == 7 && callee.edi);
            if (reads_reg) return false;
            const abi::ReturnKind kind =
                effective_return_kind(callee.return_kind);
            if ((kind == abi::ReturnKind::U32 ||
                 kind == abi::ReturnKind::Unknown) &&
                reg == 0) {
                continue;
            }
            if (kind == abi::ReturnKind::U64 && (reg == 0 || reg == 2)) {
                continue;
            }
            if (!enqueue_after(i)) return false;
            continue;
        }
        if (insn.flow == FlowClass::Trap || insn.op == Op::Int3) {
            continue;  // noreturn terminal: no continuation reads the value
        }
        if (insn.op == Op::Ret) {
            if ((insn.gpr_read_mask & bit) != 0) return false;
            const abi::ReturnKind kind =
                effective_return_kind(caller_return_kind());
            if ((kind == abi::ReturnKind::U32 ||
                 kind == abi::ReturnKind::Unknown) &&
                reg == 0) {
                return false;
            }
            if (kind == abi::ReturnKind::U64 && (reg == 0 || reg == 2)) {
                return false;
            }
            continue;
        }
        if ((insn.gpr_read_mask & bit) != 0) return false;
        bool full_write = false;
        for (u8 k = 0; k < insn.operand_count && !full_write; ++k) {
            const Operand& operand = insn.operands[k];
            if (operand.kind == OperandKind::Reg &&
                operand.reg.cls == RegClass::Gpr32 &&
                operand.reg.index == reg && operand.write &&
                operand.width_bits >= 32) {
                full_write = true;
            }
        }
        if (!full_write && (insn.gpr_write_mask & bit) != 0) {
            // Hidden full-width writes in the normalized op table.
            if ((insn.op == Op::Mul || insn.op == Op::Div ||
                 insn.op == Op::Idv || insn.op == Op::Imul) &&
                (reg == 0 || reg == 2)) {
                full_write = true;
            }
            if (insn.op == Op::Cdq && reg == 2) full_write = true;
            if (insn.op == Op::Cwde && reg == 0) full_write = true;
        }
        if (full_write) continue;
        if (!enqueue_after(i)) return false;
    }
    return true;
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
