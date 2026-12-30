#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

const IndirectOverride* Lowerer::find_indirect_override(
    guest_ea call_ea) const {
    const auto it = overrides_.find(call_ea);
    return it == overrides_.end() ? nullptr : it->second;
}

// S2c: explicit visible register writes only (hidden writes from cdq/mul/div/
// loop are excluded). Structural instructions are skipped: they are not
// lowered as ordinary guest register writes.
bool Lowerer::visible_reg_written_before(std::size_t index, u8 reg) const {
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = 0; j < index && j < insns_.size(); ++j) {
        if (states_[j].structural) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

bool Lowerer::visible_reg_written_in_block(std::size_t index, u8 reg) const {
    if (index >= insn_block_.size()) return false;
    const std::size_t block = insn_block_[index];
    if (block == kNpos || block >= blocks_.size()) return false;
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

bool Lowerer::register_defined_in_block(std::size_t index, u8 reg) const {
    if (index >= insn_block_.size()) return false;
    const std::size_t block = insn_block_[index];
    if (block == kNpos || block >= blocks_.size()) return false;
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
        if (insns_[j].op == Op::Call) {
            if (insns_[j].branch == BranchKind::Direct &&
                insns_[j].branch_target.has_value() &&
                is_divmod64_helper(*insns_[j].branch_target)) {
                if (reg == 0 || reg == 1 || reg == 2 || reg == 3) return true;
                continue;
            }
            switch (effective_return_kind(call_return_kind(j))) {
                case abi::ReturnKind::U64:
                    if (reg == 0 || reg == 2) return true;
                    break;
                case abi::ReturnKind::Void:
                case abi::ReturnKind::Double:
                    break;
                case abi::ReturnKind::U32:
                case abi::ReturnKind::Unknown:
                default:
                    if (reg == 0) return true;
                    break;
            }
        }
    }
    return false;
}

bool Lowerer::push_is_save_like(std::size_t push_index) const {
    const DecodedInsn& insn = insns_[push_index];
    if (insn.op != Op::Push || insn.operand_count == 0) return false;
    const Operand& src = insn.operands[0];
    if (src.kind != OperandKind::Reg || src.reg.cls != RegClass::Gpr32) {
        return false;
    }
    const u8 reg = src.reg.index;
    if (reg != 3 && reg != 6 && reg != 7) return false;  // ebx/esi/edi
    if (visible_reg_written_before(push_index, reg)) return false;
    bool has_pop = false;
    for (const DecodedInsn& other : insns_) {
        if (other.op == Op::Pop && other.operand_count > 0 &&
            other.operands[0].kind == OperandKind::Reg &&
            other.operands[0].reg.cls == RegClass::Gpr32 &&
            other.operands[0].reg.index == reg) {
            has_pop = true;
            break;
        }
    }
    return has_pop;
}

bool Lowerer::indirect_target_ok(const DecodedInsn& insn, std::string* expr,
                                 std::string* target_kind, std::string* detail,
                                 bool* has_abs, guest_ea* abs_ea) const {
    *has_abs = false;
    *abs_ea = 0;
    expr->clear();
    *target_kind = "unknown";
    const auto fail = [&](const std::string& text) {
        *detail = text;
        return false;
    };
    if (insn.operand_count != 1) {
        return fail("indirect call operand count " +
                    std::to_string(insn.operand_count));
    }
    const Operand& op = insn.operands[0];
    if (insn.branch == BranchKind::IndirectReg) {
        *target_kind = "reg";
        if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
            op.width_bits != 32) {
            return fail("indirect register target form");
        }
        if (!is_value_gpr_index(op.reg.index)) {
            return fail("indirect target register is a frame register");
        }
        *expr = detail::value_gpr32_name(op.reg.index);
        return true;
    }
    if (insn.branch == BranchKind::IndirectMem) {
        if (op.kind != OperandKind::Mem) {
            return fail("indirect memory target operand");
        }
        if (op.width_bits != 32) {
            *target_kind = "mem";
            return fail("indirect target width " + std::to_string(op.width_bits));
        }
        const MemOperand& mem = op.mem;
        const bool mem_fsgs = is_fsgs_segment(mem.segment);
        const bool insn_fsgs = is_fsgs_segment(insn.seg_override);
        const bool absolute = !mem.has_base && !mem.has_index &&
                              mem.address_width_bits == 32 && !mem_fsgs &&
                              !insn_fsgs;
        if (absolute) {
            *has_abs = true;
            *abs_ea = static_cast<guest_ea>(static_cast<u32>(
                mem.has_disp ? mem.disp : 0));
            *target_kind = "abs";
        } else if (mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                   mem.base.index == 5) {
            *target_kind = "ebp";
        } else if (mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                   mem.index.index == 5) {
            *target_kind = "ebp";
        } else {
            *target_kind = "mem";
        }
        const MemPlan plan = plan_memory(insn, op, false);
        if (!plan.ok) {
            return fail("target memory read plan failed: " +
                        std::string(reason_name(plan.reason)) + " (" +
                        plan.detail + ")");
        }
        const ReadResult read = read_operand(op, insn, false);
        if (!read.ok) {
            return fail("target memory read failed: " +
                        std::string(reason_name(read.reason)) + " (" +
                        read.detail + ")");
        }
        *expr = read.expr;
        return true;
    }
    return fail("unsupported indirect branch kind");
}

TargetState Lowerer::apply_target_transfer(TargetState state,
                                           std::size_t index) const {
    if (!state.valid) return state;
    const DecodedInsn& insn = insns_[index];
    const InsnState& st = states_[index];
    // Self-mov / self-lea no-ops are hotpatch placeholders and do not write.
    if (st.structural_noop) return state;
    const auto kill = [&](u8 reg) {
        const int slot = target_reg_slot(reg);
        if (slot >= 0) state.regs[static_cast<std::size_t>(slot)] = target_unknown();
    };
    if (insn.op == Op::Call) {
        // Target resolution records the call target before this transfer; the
        // standard ABI then kills eax/ecx/edx and preserves ebx/esi/edi.
        // __alldvrm / __aulldvrm also overwrite ebx with the high remainder.
        kill(0);
        kill(1);
        kill(2);
        if (insn.branch == BranchKind::Direct &&
            insn.branch_target.has_value() &&
            is_divmod64_helper(*insn.branch_target)) {
            kill(3);
        }
        return state;
    }
    if (st.structural || st.manual_pre) {
        // Structural/manual instructions only conservatively kill their
        // actual register writes (including hidden writes).
        for (const u8 g : kValueGprs) {
            if ((insn.gpr_write_mask & gpr_bit(g)) != 0) kill(g);
        }
        return state;
    }
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
            dst.width_bits == 32 && is_value_gpr_index(dst.reg.index)) {
            TargetValue result = target_unknown();
            if (src.kind == OperandKind::Imm && src.width_bits == 32) {
                result = target_const(static_cast<u32>(src.imm));
            } else if (src.kind == OperandKind::Reg &&
                       src.reg.cls == RegClass::Gpr32 &&
                       src.width_bits == 32) {
                const int src_slot = target_reg_slot(src.reg.index);
                if (src_slot >= 0) {
                    result = state.regs[static_cast<std::size_t>(src_slot)];
                }
            } else if (src.kind == OperandKind::Mem &&
                       src.width_bits == 32) {
                const MemOperand& mem = src.mem;
                const bool absolute =
                    !mem.has_base && !mem.has_index &&
                    mem.address_width_bits == 32 &&
                    !is_fsgs_segment(mem.segment) &&
                    !is_fsgs_segment(insn.seg_override);
                if (absolute) {
                    result = target_abs_slot(static_cast<u32>(
                        mem.has_disp ? mem.disp : 0));
                }
            }
            const int dst_slot = target_reg_slot(dst.reg.index);
            state.regs[static_cast<std::size_t>(dst_slot)] = result;
            return state;
        }
    }
    if (insn.op == Op::Lea && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
            dst.width_bits == 32 && is_value_gpr_index(dst.reg.index) &&
            src.kind == OperandKind::Mem) {
            const MemOperand& mem = src.mem;
            const bool absolute =
                !mem.has_base && !mem.has_index &&
                mem.address_width_bits == 32 &&
                !is_fsgs_segment(mem.segment) &&
                !is_fsgs_segment(insn.seg_override);
            const int dst_slot = target_reg_slot(dst.reg.index);
            state.regs[static_cast<std::size_t>(dst_slot)] =
                absolute ? target_const(static_cast<u32>(
                               mem.has_disp ? mem.disp : 0))
                         : target_unknown();
            return state;
        }
    }
    for (const u8 g : kValueGprs) {
        if ((insn.gpr_write_mask & gpr_bit(g)) != 0) kill(g);
    }
    return state;
}

void Lowerer::target_analysis_written_slots() {
    target_written_abs_.clear();
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
            const Operand& operand = insn.operands[op_index];
            if (operand.kind != OperandKind::Mem || !operand.write) continue;
            const MemOperand& mem = operand.mem;
            if (mem.has_base || mem.has_index) continue;
            if (mem.address_width_bits != 32) continue;
            if (is_fsgs_segment(mem.segment) ||
                is_fsgs_segment(insn.seg_override)) {
                continue;
            }
            const u32 ea = static_cast<u32>(mem.has_disp ? mem.disp : 0);
            u32 bytes = operand.width_bits == 0
                            ? 4u
                            : static_cast<u32>((operand.width_bits + 7) / 8);
            if (bytes == 0) bytes = 1;
            const u64 end = static_cast<u64>(ea) + bytes;
            target_written_abs_.push_back(Interval{
                static_cast<guest_ea>(ea),
                static_cast<guest_ea>(
                    end > 0x100000000ull ? 0xFFFFFFFFu
                                         : static_cast<u32>(end))});
        }
    }
    std::sort(target_written_abs_.begin(), target_written_abs_.end(),
              [](const Interval& a, const Interval& b) {
                  return a.begin < b.begin ||
                         (a.begin == b.begin && a.end < b.end);
              });
    std::vector<Interval> merged;
    for (const Interval& interval : target_written_abs_) {
        if (!merged.empty() &&
            interval.begin <= merged.back().end) {
            if (interval.end > merged.back().end) {
                merged.back().end = interval.end;
            }
        } else {
            merged.push_back(interval);
        }
    }
    target_written_abs_ = std::move(merged);
}

bool Lowerer::target_abs_slot_written(guest_ea slot) const {
    if (target_written_abs_.empty()) return false;
    // A 4-byte slot [slot, slot+4) is invalidated by any recorded absolute
    // write interval that overlaps it, including writes whose start lies
    // inside the slot (slot+1..slot+3). Use u64 so slot+4 cannot wrap.
    const u64 slot_begin = static_cast<u64>(slot);
    const u64 slot_end = slot_begin + 4;
    std::size_t lo = 0;
    std::size_t hi = target_written_abs_.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (static_cast<u64>(target_written_abs_[mid].begin) < slot_end) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) return false;
    const Interval& interval = target_written_abs_[lo - 1];
    return static_cast<u64>(interval.end) > slot_begin;
}

const EmitImportContract* Lowerer::find_import_contract(guest_ea slot) const {
    if (in_.target_index == nullptr) return nullptr;
    const auto& imports = in_.target_index->imports;
    const auto it = std::lower_bound(
        imports.begin(), imports.end(), slot,
        [](const EmitImportContract& entry, guest_ea value) {
            return entry.slot_ea < value;
        });
    if (it == imports.end() || it->slot_ea != slot) return nullptr;
    return &*it;
}

const EmitAbsSlot* Lowerer::find_abs_slot(guest_ea slot) const {
    if (in_.target_index == nullptr) return nullptr;
    const auto& slots = in_.target_index->abs_slots;
    const auto it = std::lower_bound(
        slots.begin(), slots.end(), slot,
        [](const EmitAbsSlot& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == slots.end() || it->ea != slot) return nullptr;
    return &*it;
}

bool Lowerer::target_in_code_range(guest_ea ea) const {
    if (in_.target_index == nullptr) return false;
    const auto& ranges = in_.target_index->code_ranges;
    if (ranges.empty()) return false;
    std::size_t lo = 0;
    std::size_t hi = ranges.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (ranges[mid].begin <= ea) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) return false;
    const EmitCodeRange& range = ranges[lo - 1];
    return ea < range.end;
}

TargetResolutionInfo Lowerer::resolve_indirect_target_constant(
    u32 value, guest_ea source_slot, bool has_source_slot) const {
    TargetResolutionInfo info;
    info.resolution = TargetResolution::Unresolved;
    info.token = "unresolved";
    info.form_resolvable = true;
    if (has_source_slot) {
        info.slot_ea = source_slot;
        info.has_slot = true;
    }
    if (in_.index == nullptr) {
        info.detail = "no EmitIndex";
        return info;
    }
    const auto& thunks = in_.index->imports;
    const auto thunk_it = std::lower_bound(
        thunks.begin(), thunks.end(), value,
        [](const EmitImportThunk& entry, guest_ea entry_ea) {
            return entry.entry_ea < entry_ea;
        });
    if (thunk_it != thunks.end() && thunk_it->entry_ea == value) {
        const guest_ea slot = thunk_it->slot_ea;
        if (target_abs_slot_written(slot)) {
            info.detail = "absolute slot written in function";
            return info;
        }
        const EmitImportContract* contract = find_import_contract(slot);
        if (contract == nullptr) {
            info.detail = "import contract not provided";
            return info;
        }
        info.resolution = TargetResolution::Import;
        info.resolved_ea = slot;
        if (!has_source_slot) {
            info.slot_ea = slot;
            info.has_slot = true;
        }
        const std::string key =
            contract->by_ordinal
                ? ("#" + std::to_string(contract->ordinal))
                : contract->name;
        info.token = "import " + escape_target_identity(contract->dll) + "!" +
                     escape_target_identity(key);
        return info;
    }
    const auto& abis = in_.index->abis;
    const auto abi_it = std::lower_bound(
        abis.begin(), abis.end(), value,
        [](const EmitAbiEntry& entry, guest_ea entry_ea) {
            return entry.ea < entry_ea;
        });
    if (abi_it != abis.end() && abi_it->ea == value) {
        info.resolution = TargetResolution::GroupFunction;
        info.resolved_ea = value;
        info.token = "func " + detail::format_ea_upper(value);
        return info;
    }
    if (target_in_code_range(value)) {
        info.resolution = TargetResolution::CodeOutsideGroups;
        info.resolved_ea = value;
        info.token = "code " + detail::format_ea_upper(value);
        return info;
    }
    info.detail = "target value not code";
    return info;
}

TargetResolutionInfo Lowerer::resolve_indirect_target_slot(
    guest_ea slot, bool from_abs_operand, guest_ea abs_operand) const {
    (void)from_abs_operand;
    (void)abs_operand;
    TargetResolutionInfo info;
    info.resolution = TargetResolution::Unresolved;
    info.token = "unresolved";
    info.form_resolvable = true;
    if (target_abs_slot_written(slot)) {
        info.detail = "absolute slot written in function";
        return info;
    }
    if (const EmitImportContract* contract = find_import_contract(slot)) {
        info.resolution = TargetResolution::Import;
        info.resolved_ea = slot;
        info.slot_ea = slot;
        info.has_slot = true;
        const std::string key =
            contract->by_ordinal
                ? ("#" + std::to_string(contract->ordinal))
                : contract->name;
        info.token = "import " + escape_target_identity(contract->dll) + "!" +
                     escape_target_identity(key);
        return info;
    }
    if (const EmitAbsSlot* abs_slot = find_abs_slot(slot)) {
        TargetResolutionInfo inner =
            resolve_indirect_target_constant(abs_slot->value, slot, true);
        inner.form_resolvable = true;
        return inner;
    }
    info.detail = "absolute slot not initialized";
    return info;
}

TargetResolutionInfo Lowerer::resolve_indirect_target_value(
    std::size_t index, const TargetState& state) const {
    TargetResolutionInfo info;
    info.resolution = TargetResolution::NotAttempted;
    info.token = "not_attempted";
    info.form_resolvable = false;
    const DecodedInsn& insn = insns_[index];
    if (insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32 &&
        insn.operands[0].width_bits == 32) {
        info.form_resolvable = true;
        info.resolution = TargetResolution::Unresolved;
        info.token = "unresolved";
        const int slot = target_reg_slot(insn.operands[0].reg.index);
        if (slot < 0) {
            info.detail = "target register is not tracked";
            return info;
        }
        const TargetValue value = state.regs[static_cast<std::size_t>(slot)];
        switch (value.kind) {
            case TargetValueKind::Bottom:
            case TargetValueKind::Unknown:
                info.detail = "target value unknown";
                return info;
            case TargetValueKind::Multi:
                info.resolution = TargetResolution::MultipleCandidates;
                info.token = "multi";
                info.detail.clear();
                return info;
            case TargetValueKind::Const: {
                TargetResolutionInfo resolved = resolve_indirect_target_constant(
                    value.value, 0, false);
                resolved.form_resolvable = true;
                return resolved;
            }
            case TargetValueKind::AbsSlot: {
                TargetResolutionInfo resolved =
                    resolve_indirect_target_slot(value.value, false, 0);
                resolved.form_resolvable = true;
                return resolved;
            }
        }
        return info;
    }
    if (insn.branch == BranchKind::IndirectMem && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Mem &&
        insn.operands[0].width_bits == 32) {
        const MemOperand& mem = insn.operands[0].mem;
        const bool absolute =
            !mem.has_base && !mem.has_index &&
            mem.address_width_bits == 32 &&
            !is_fsgs_segment(mem.segment) &&
            !is_fsgs_segment(insn.seg_override);
        if (absolute) {
            const guest_ea slot =
                static_cast<guest_ea>(static_cast<u32>(mem.has_disp ? mem.disp : 0));
            TargetResolutionInfo resolved =
                resolve_indirect_target_slot(slot, true, slot);
            resolved.form_resolvable = true;
            return resolved;
        }
    }
    return info;
}

bool Lowerer::target_group_abi_usable(guest_ea target_ea, u32* slots,
                                      bool* required,
                                      std::string* detail) const {
    *slots = 0;
    for (std::size_t i = 0; i < 6; ++i) required[i] = false;
    const auto unavailable = [&](const std::string& text) {
        *detail = "target ABI unavailable: " + text;
        return false;
    };
    if (in_.index == nullptr) return unavailable("no EmitIndex");
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), target_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != target_ea) {
        return unavailable("target not in group index");
    }
    if (it->label_only) return unavailable("label-only group");
    if (it->abi == nullptr) return unavailable("no ABI resolution");
    const abi::BodyAbiResolution& abi = *it->abi;
    if (!abi.generated) {
        std::string text = "no generated ABI";
        if (!abi.unsupported_reason.empty()) {
            text += ": " + abi.unsupported_reason;
        }
        return unavailable(text);
    }
    if (!call_gate_reliable(abi)) {
        std::string text = "unreliable";
        const std::string blocking = blocking_unknown_reasons(abi);
        if (!blocking.empty()) text += " unknown_reasons=" + blocking;
        if (abi.width_unconfirmed) text += " width_unconfirmed";
        if (abi.type_unconfirmed) text += " type_unconfirmed";
        if (!abi.unsupported_reason.empty()) {
            text += " unsupported_reason=" + abi.unsupported_reason;
        }
        return unavailable(text);
    }
    for (const abi::BodyStackArg& arg : abi.stack_params) {
        if (!stack_arg_width_supported(arg)) {
            return unavailable("stack argument wider than 32 bits");
        }
    }
    const std::vector<u32> offsets = callee_stack_offsets(abi);
    const u32 count = offsets.empty()
                          ? 0u
                          : static_cast<u32>(offsets.back() / 4u + 1u);
    if (offsets.size() != count) {
        std::string text = "sparse stack offsets [";
        for (std::size_t k = 0; k < offsets.size(); ++k) {
            if (k != 0) text += ",";
            text += std::to_string(offsets[k]);
        }
        text += "]";
        return unavailable(text);
    }
    for (std::size_t k = 0; k < offsets.size(); ++k) {
        if (offsets[k] != static_cast<u32>(k) * 4u) {
            return unavailable("non-contiguous stack offsets");
        }
    }
    if (count > 16) return unavailable("stack slots > 16");
    *slots = count;
    required[0] = abi.eax;
    required[1] = abi.ecx;
    required[2] = abi.edx;
    required[3] = abi.ebx;
    required[4] = abi.esi;
    required[5] = abi.edi;
    return true;
}

bool Lowerer::target_import_abi_usable(const EmitImportContract& contract,
                                       u32* slots, std::string* detail) const {
    if (contract.is_cdecl_varargs) {
        if (contract.state != ImportContractState::VarArgs) {
            *detail = std::string("contract=") +
                      import_contract_state_name(contract.state);
            return false;
        }
        if (contract.stack_slots > 16) {
            *detail = "contract=cdecl_varargs; fixed stack slots > 16";
            return false;
        }
        *slots = contract.stack_slots;
        return true;
    }
    if (contract.state != ImportContractState::Usable) {
        *detail = std::string("contract=") +
                  import_contract_state_name(contract.state);
        return false;
    }
    if (contract.stack_slots > 16) {
        *detail = "contract=ok; stack slots > 16";
        return false;
    }
    *slots = contract.stack_slots;
    return true;
}

bool Lowerer::target_register_available(std::size_t call_index, u8 reg,
                                        u8 target_reg,
                                        bool target_is_reg) const {
    if (target_is_reg && reg == target_reg) return false;
    const u8 bit = gpr_bit(reg);
    const auto writer = [&](std::size_t j) {
        const DecodedInsn& insn = insns_[j];
        if (states_[j].structural_noop) return false;
        if (insn.op == Op::Call) {
            if (insn.branch == BranchKind::Direct &&
                insn.branch_target.has_value() &&
                is_divmod64_helper(*insn.branch_target)) {
                return reg == 0 || reg == 1 || reg == 2 || reg == 3;
            }
            switch (effective_return_kind(call_return_kind(j))) {
                case abi::ReturnKind::U64:
                    return reg == 0 || reg == 2;
                case abi::ReturnKind::Void:
                case abi::ReturnKind::Double:
                    return false;
                case abi::ReturnKind::U32:
                case abi::ReturnKind::Unknown:
                default:
                    return reg == 0;
            }
        }
        if ((insn.gpr_write_mask & bit) != 0) return true;
        if (states_[j].structural && states_[j].save_pop &&
            states_[j].save_pop_reg == reg) {
            return true;
        }
        return false;
    };
    long nearest = -1;
    for (std::size_t j = 0; j < call_index && j < insns_.size(); ++j) {
        if (writer(j)) nearest = static_cast<long>(j);
    }
    if (nearest >= 0) {
        const std::size_t j = static_cast<std::size_t>(nearest);
        if (j < insn_block_.size() && j < states_.size() &&
            insn_block_[j] == insn_block_[call_index] &&
            (insns_[j].visible_gpr_write_mask & bit) != 0 &&
            !states_[j].manual_pre && !states_[j].structural &&
            insns_[j].op != Op::Call) {
            return true;
        }
        return false;
    }
    if (!is_abi_param_reg(reg)) return false;
    // No writer at all: entry inheritance. For eax any prior call is a
    // writer, so "no writer" already implies there is no prior call.
    return true;
}

bool Lowerer::target_register_extra(std::size_t call_index, u8 reg,
                                    u8 target_reg,
                                    bool target_is_reg) const {
    if (target_is_reg && reg == target_reg) return false;
    if (call_index >= insn_block_.size()) return false;
    const std::size_t block = insn_block_[call_index];
    if (block == kNpos || block >= blocks_.size()) return false;
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = blocks_[block].begin; j < call_index; ++j) {
        if (j >= states_.size()) break;
        if (states_[j].structural_noop) continue;
        if (states_[j].manual_pre || states_[j].structural) continue;
        if (insns_[j].op == Op::Call) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

std::string Lowerer::target_extra_ignored(std::size_t call_index,
                                          u8 required_mask, u8 target_reg,
                                          bool target_is_reg) const {
    static constexpr std::array<u8, 6> kOrder = {1, 2, 0, 3, 6, 7};
    std::string out;
    for (const u8 reg : kOrder) {
        if ((required_mask & gpr_bit(reg)) != 0) continue;
        if (!target_register_extra(call_index, reg, target_reg, target_is_reg)) {
            continue;
        }
        if (!out.empty()) out += ",";
        out += detail::value_gpr32_name(reg);
    }
    return out;
}

std::string Lowerer::format_target_note(const IndirectPlan& plan,
                                        const std::string& old_detail) const {
    std::string src;
    if (plan.abi_source == TargetAbiSource::Override) {
        src = "override";
    } else if (plan.abi_source == TargetAbiSource::GroupAbi ||
               plan.abi_source == TargetAbiSource::ImportContract) {
        src = "target";
    } else if (plan.abi_source == TargetAbiSource::None &&
               plan.target_attempted &&
               plan.target_resolution != TargetResolution::NotAttempted) {
        src = "target";
    } else {
        src = "infer";
    }
    std::string abi;
    switch (plan.abi_source) {
        case TargetAbiSource::Override: abi = "override"; break;
        case TargetAbiSource::GroupAbi: abi = "group_abi"; break;
        case TargetAbiSource::ImportContract: abi = "import_contract"; break;
        case TargetAbiSource::CallSiteInfer: abi = "infer"; break;
        case TargetAbiSource::None:
            abi = src == "target" ? "unavailable" : "infer";
            break;
    }
    std::string note = "src=" + src + "; target=" + plan.target_identity +
                       "; abi=" + abi;
    if (!plan.extra_ignored.empty()) {
        note += "; extra_ignored=" + plan.extra_ignored;
    }
    if (!old_detail.empty()) {
        note += " | " + old_detail;
    }
    return note;
}

void Lowerer::analyze_indirect_targets() {
    target_worklist_failed_ = false;
    target_resolutions_.assign(insns_.size(), TargetResolutionInfo{});
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        const bool indirect_branch =
            insn.op == Op::Call ||
            (insn.op == Op::Jmp && insn.branch != BranchKind::Direct);
        if (!indirect_branch || insn.branch == BranchKind::Direct) continue;
        TargetResolutionInfo info;
        bool resolvable = false;
        if (insn.branch == BranchKind::IndirectReg &&
            insn.operand_count == 1 &&
            insn.operands[0].kind == OperandKind::Reg &&
            insn.operands[0].reg.cls == RegClass::Gpr32 &&
            insn.operands[0].width_bits == 32) {
            resolvable = true;
        } else if (insn.branch == BranchKind::IndirectMem &&
                   insn.operand_count == 1 &&
                   insn.operands[0].kind == OperandKind::Mem &&
                   insn.operands[0].width_bits == 32) {
            const MemOperand& mem = insn.operands[0].mem;
            resolvable =
                !mem.has_base && !mem.has_index &&
                mem.address_width_bits == 32 &&
                !is_fsgs_segment(mem.segment) &&
                !is_fsgs_segment(insn.seg_override);
        }
        if (in_.target_index != nullptr && resolvable) {
            info.resolution = TargetResolution::Unresolved;
            info.token = "unresolved";
            info.form_resolvable = true;
        } else {
            info.resolution = TargetResolution::NotAttempted;
            info.token = "not_attempted";
            info.form_resolvable = false;
        }
        target_resolutions_[i] = info;
    }
    if (in_.target_index == nullptr) return;
    target_analysis_written_slots();
    target_states_.assign(blocks_.size(), TargetState{});
    if (entry_block_ != kNpos && entry_block_ < target_states_.size()) {
        target_states_[entry_block_].valid = true;
        for (TargetValue& value : target_states_[entry_block_].regs) {
            value = target_unknown();
        }
    }
    if (blocks_.empty()) return;
    std::vector<bool> queued(blocks_.size(), false);
    std::vector<std::size_t> work;
    if (entry_block_ != kNpos && entry_block_ < blocks_.size()) {
        queued[entry_block_] = true;
        work.push_back(entry_block_);
    }
    const std::size_t limit =
        opt_.target_worklist_update_limit != 0
            ? opt_.target_worklist_update_limit
            : 18u * blocks_.size();
    std::size_t updates = 0;
    std::size_t pops = 0;
    bool failed = false;
    while (!work.empty() && !failed) {
        const std::size_t b = work.back();
        work.pop_back();
        queued[b] = false;
        ++pops;
        if (pops > blocks_.size() + limit) {
            failed = true;
            break;
        }
        TargetState out = target_states_[b];
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            out = apply_target_transfer(out, i);
        }
        if (!out.valid) continue;
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= blocks_.size() || !blocks_[succ].reachable) continue;
            TargetState joined =
                join_target_state(target_states_[succ], out);
            if (target_state_equal(joined, target_states_[succ])) continue;
            if (updates >= limit) {
                failed = true;
                break;
            }
            target_states_[succ] = joined;
            ++updates;
            if (!queued[succ]) {
                queued[succ] = true;
                work.push_back(succ);
            }
        }
    }
    if (failed) {
        target_worklist_failed_ = true;
        // Resolvable forms keep their default Unresolved; NotAttempted stays.
        return;
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        TargetState state = target_states_[b];
        if (!state.valid) continue;
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& insn = insns_[i];
            if ((insn.op == Op::Call || insn.op == Op::Jmp) &&
                insn.branch != BranchKind::Direct) {
                target_resolutions_[i] =
                    resolve_indirect_target_value(i, state);
            }
            state = apply_target_transfer(state, i);
        }
    }
}

CallSiteCandidate Lowerer::call_site_candidates(
    std::size_t index, std::size_t block,
    const std::vector<PendingRef>& pending) const {
    CallSiteCandidate out;
    const DecodedInsn& insn = insns_[index];
    const bool target_is_reg =
        insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32;
    const u8 target_reg = target_is_reg ? insn.operands[0].reg.index : 255;
    const bool target_reg_ecx = target_is_reg && target_reg == 1;

    // Candidate signature (also written to indirect_calls.tsv / indirect
    // jump records for manual sites). The pending window ends at the previous
    // call in this basic block: a call clobbers the caller-saved scratch
    // registers, so a write before that call is no longer live signature
    // evidence.
    std::size_t pending_window_begin = blocks_[block].begin;
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if (insns_[j].op == Op::Call) pending_window_begin = j + 1;
    }
    const auto last_write_in_window = [&](u8 reg, std::size_t before) {
        std::size_t result = kNpos;
        for (std::size_t j = pending_window_begin; j < before; ++j) {
            if (states_[j].structural) continue;
            if ((insns_[j].visible_gpr_write_mask & gpr_bit(reg)) != 0) {
                result = j;
            }
        }
        return result;
    };
    const auto mem_base_is = [](const MemOperand& mem, u8 reg) {
        return mem.has_base && !mem.has_index &&
               mem.address_width_bits == 32 &&
               mem.base.cls == RegClass::Gpr32 &&
               mem.base.index == reg;
    };
    const auto mov_32_loads_mem = [&](const DecodedInsn& candidate,
                                      u8 dest_reg,
                                      const MemOperand** out_mem) {
        if (candidate.op != Op::Mov || candidate.operand_count != 2 ||
            candidate.lock) {
            return false;
        }
        const Operand& dst = candidate.operands[0];
        const Operand& src = candidate.operands[1];
        if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
            dst.reg.index != dest_reg || dst.width_bits != 32 ||
            src.kind != OperandKind::Mem || src.width_bits != 32 ||
            src.mem.address_width_bits != 32) {
            return false;
        }
        if (out_mem != nullptr) *out_mem = &src.mem;
        return true;
    };

    // Candidate signature for unresolved indirect branches. ECX/EDX are
    // parameters only with an explicit visible write in the pending window;
    // EDX is no longer guessed from a same-block write at all (only a known
    // target ABI or an explicit override may still select it). The r32 target
    // register is never an argument.
    const std::size_t last_ecx_write = last_write_in_window(1, index);
    bool com_vtable_in_ecx = false;
    if (last_ecx_write != kNpos) {
        const MemOperand* ecx_source = nullptr;
        if (mov_32_loads_mem(insns_[last_ecx_write], 1, &ecx_source)) {
            if (insn.branch == BranchKind::IndirectMem &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem &&
                mem_base_is(insn.operands[0].mem, 1)) {
                // call [ecx + off]
                com_vtable_in_ecx = true;
            } else if (target_is_reg) {
                // mov r, [ecx + off]; call r
                const std::size_t target_write =
                    last_write_in_window(target_reg, index);
                const MemOperand* target_source = nullptr;
                if (target_write != kNpos &&
                    mov_32_loads_mem(insns_[target_write], target_reg,
                                     &target_source) &&
                    mem_base_is(*target_source, 1)) {
                    com_vtable_in_ecx = true;
                }
            }
        }
    }

    // COM __stdcall shape: the object's vtable pointer is loaded into a GPR
    // (vtable_reg = [obj_reg]), the target comes from [vtable_reg + off],
    // and the last pending push pushes obj_reg itself (`this` on the stack).
    // A real __thiscall keeps this in ECX (e.g. 0x0047967E) and does not
    // match: its last push is not the object register.
    const std::size_t arg_window = non_save_pending_count(pending);
    bool com_this_on_stack = false;
    if (arg_window > 0) {
        const std::size_t push_index =
            pending.back().kind == PendingRef::Kind::Push
                ? pending.back().push_index
                : kNpos;
        if (push_index != kNpos && push_index < index &&
            push_index < insns_.size() &&
            insns_[push_index].op == Op::Push &&
            insns_[push_index].operand_count >= 1 &&
            insns_[push_index].operands[0].kind == OperandKind::Reg &&
            insns_[push_index].operands[0].reg.cls == RegClass::Gpr32) {
            const u8 obj_reg = insns_[push_index].operands[0].reg.index;
            std::size_t target_write = kNpos;
            u8 vtable_reg = 255;
            if (insn.branch == BranchKind::IndirectMem &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem &&
                insn.operands[0].mem.has_base &&
                !insn.operands[0].mem.has_index &&
                insn.operands[0].mem.address_width_bits == 32 &&
                insn.operands[0].mem.base.cls == RegClass::Gpr32) {
                vtable_reg = insn.operands[0].mem.base.index;
                target_write = index;
            } else if (target_is_reg) {
                target_write = last_write_in_window(target_reg, index);
                const MemOperand* target_source = nullptr;
                if (target_write != kNpos &&
                    mov_32_loads_mem(insns_[target_write], target_reg,
                                     &target_source) &&
                    target_source->has_base && !target_source->has_index &&
                    target_source->base.cls == RegClass::Gpr32 &&
                    target_source->address_width_bits == 32) {
                    vtable_reg = target_source->base.index;
                }
            }
            if (vtable_reg != 255 && vtable_reg != obj_reg) {
                const std::size_t scan_limit =
                    target_write == index ? index : target_write;
                const std::size_t vtable_write =
                    last_write_in_window(vtable_reg, scan_limit);
                const MemOperand* vtable_source = nullptr;
                if (vtable_write != kNpos && vtable_write < push_index &&
                    mov_32_loads_mem(insns_[vtable_write], vtable_reg,
                                     &vtable_source) &&
                    mem_base_is(*vtable_source, obj_reg) &&
                    vtable_source->disp == 0) {
                    bool obj_reg_stable = true;
                    for (std::size_t j = vtable_write + 1; j < push_index;
                         ++j) {
                        if (states_[j].structural) continue;
                        if ((insns_[j].visible_gpr_write_mask &
                             gpr_bit(obj_reg)) != 0) {
                            obj_reg_stable = false;
                            break;
                        }
                    }
                    if (obj_reg_stable) com_this_on_stack = true;
                }
            }
        }
    }

    // Live-in `ecx` vtable call heuristic:
    // When `insn` is an indirect `call`, no prior `Op::Call` or visible write
    // to `ecx` occurred earlier in this block (so `ecx` came live-in from a
    // predecessor), and the call target is loaded via a vtable dereference
    // rooted at `[ecx]` (`mov r_vtbl, [ecx]` followed by
    // `mov r_target, [r_vtbl + disp]` or `call [r_vtbl + disp]`), infer `ecx`
    // as `this` unless a pending push passes `ecx` (or a copy of `ecx` from
    // `mov r, ecx`) on the stack (COM `__stdcall` shape).
    bool live_in_ecx_vtable_call = false;
    if (insn.op == Op::Call && !target_reg_ecx && last_ecx_write == kNpos &&
        !com_this_on_stack) {
        bool ecx_written_or_clobbered_in_block = false;
        for (std::size_t j = blocks_[block].begin; j < index; ++j) {
            if (states_[j].structural) continue;
            if (insns_[j].op == Op::Call ||
                (insns_[j].visible_gpr_write_mask & gpr_bit(1)) != 0) {
                ecx_written_or_clobbered_in_block = true;
                break;
            }
        }
        bool ecx_pushed_as_arg = false;
        if (!ecx_written_or_clobbered_in_block) {
            for (const PendingRef& ref : pending) {
                if (ref.kind != PendingRef::Kind::Push) continue;
                const std::size_t p_idx = ref.push_index;
                if (p_idx >= index || p_idx >= insns_.size()) continue;
                const DecodedInsn& push_insn = insns_[p_idx];
                if (push_insn.op != Op::Push || push_insn.operand_count < 1 ||
                    push_insn.operands[0].kind != OperandKind::Reg ||
                    push_insn.operands[0].reg.cls != RegClass::Gpr32) {
                    continue;
                }
                const u8 pushed_reg = push_insn.operands[0].reg.index;
                if (pushed_reg == 1) {
                    ecx_pushed_as_arg = true;
                    break;
                }
                const std::size_t reg_write =
                    last_write_in_window(pushed_reg, p_idx);
                if (reg_write != kNpos) {
                    const DecodedInsn& w = insns_[reg_write];
                    if (w.op == Op::Mov && w.operand_count == 2 && !w.lock &&
                        w.operands[0].kind == OperandKind::Reg &&
                        w.operands[0].reg.cls == RegClass::Gpr32 &&
                        w.operands[0].reg.index == pushed_reg &&
                        w.operands[0].width_bits == 32 &&
                        w.operands[1].kind == OperandKind::Reg &&
                        w.operands[1].reg.cls == RegClass::Gpr32 &&
                        w.operands[1].reg.index == 1 &&
                        w.operands[1].width_bits == 32) {
                        ecx_pushed_as_arg = true;
                        break;
                    }
                }
            }
        }
        if (!ecx_written_or_clobbered_in_block && !ecx_pushed_as_arg) {
            std::size_t target_write = kNpos;
            u8 vtable_reg = 255;
            if (insn.branch == BranchKind::IndirectMem &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem &&
                insn.operands[0].mem.has_base &&
                !insn.operands[0].mem.has_index &&
                insn.operands[0].mem.address_width_bits == 32 &&
                insn.operands[0].mem.base.cls == RegClass::Gpr32) {
                vtable_reg = insn.operands[0].mem.base.index;
                target_write = index;
            } else if (target_is_reg) {
                target_write = last_write_in_window(target_reg, index);
                const MemOperand* target_source = nullptr;
                if (target_write != kNpos &&
                    mov_32_loads_mem(insns_[target_write], target_reg,
                                     &target_source) &&
                    target_source->has_base && !target_source->has_index &&
                    target_source->base.cls == RegClass::Gpr32 &&
                    target_source->address_width_bits == 32) {
                    vtable_reg = target_source->base.index;
                }
            }
            if (vtable_reg != 255 && vtable_reg != 1) {
                const std::size_t scan_limit =
                    target_write == index ? index : target_write;
                const std::size_t vtable_write =
                    last_write_in_window(vtable_reg, scan_limit);
                const MemOperand* vtable_source = nullptr;
                if (vtable_write != kNpos &&
                    mov_32_loads_mem(insns_[vtable_write], vtable_reg,
                                     &vtable_source) &&
                    mem_base_is(*vtable_source, 1) &&
                    vtable_source->disp == 0) {
                    live_in_ecx_vtable_call = true;
                }
            }
        }
    }

    bool last_ecx_pushed_as_arg = false;
    if (last_ecx_write != kNpos) {
        for (const PendingRef& ref : pending) {
            if (ref.kind != PendingRef::Kind::Push) continue;
            const std::size_t p_idx = ref.push_index;
            if (p_idx <= last_ecx_write || p_idx >= index ||
                p_idx >= insns_.size()) {
                continue;
            }
            const DecodedInsn& push_insn = insns_[p_idx];
            if (push_insn.op == Op::Push && push_insn.operand_count >= 1 &&
                push_insn.operands[0].kind == OperandKind::Reg &&
                push_insn.operands[0].reg.cls == RegClass::Gpr32 &&
                push_insn.operands[0].reg.index == 1) {
                last_ecx_pushed_as_arg = true;
                break;
            }
        }
    }

    out.ecx = !target_reg_ecx && !com_this_on_stack &&
              ((last_ecx_write != kNpos && !com_vtable_in_ecx &&
                !last_ecx_pushed_as_arg) ||
               live_in_ecx_vtable_call);
    out.edx = false;
    out.stack_args = static_cast<u8>(arg_window > 255 ? 255 : arg_window);
    return out;
}

CallSiteSignature Lowerer::infer_call_site_signature(
    std::size_t index, std::size_t block,
    const std::vector<PendingRef>& pending, bool pending_lost,
    bool tail_jump, bool has_abs_target, guest_ea abs_target) const {
    CallSiteSignature out;
    const DecodedInsn& insn = insns_[index];
    const CallSiteCandidate cand =
        call_site_candidates(index, block, pending);
    out.ecx = cand.ecx;
    out.edx = cand.edx;
    out.stack_args = cand.stack_args;
    const bool target_is_reg =
        insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32;
    const u8 target_reg = target_is_reg ? insn.operands[0].reg.index : 255;
    const bool target_reg_ecx = target_is_reg && target_reg == 1;
    const bool target_reg_edx = target_is_reg && target_reg == 2;
    std::vector<std::pair<Reason, std::string>> unsupported;
    std::vector<std::pair<Reason, std::string>> ambiguous;

    const u8 target_defined =
        index < call_target_def_before_.size()
            ? call_target_def_before_[index]
            : 0;
    if (target_is_reg &&
        (target_defined & gpr_bit(target_reg)) == 0) {
        ambiguous.push_back(
            {Reason::IndirectTargetAmbiguous,
             "target register " + std::string(detail::value_gpr32_name(target_reg)) +
                 " inherited (no same-block write)"});
    }
    const bool block_head =
        (index == blocks_[block].begin && index != entry_index_) ||
        (index < is_branch_target_.size() && is_branch_target_[index]);
    std::size_t block_head_ambiguous_pos = ambiguous.size();
    bool block_head_ambiguous = false;
    if (block_head && !opt_.optimistic_indirect_pending) {
        ambiguous.push_back(
            {Reason::IndirectSignatureAmbiguous,
             std::string(tail_jump ? "tail jmp at block head/join"
                                   : "call at block head/join")});
        block_head_ambiguous = true;
    }
    if (pending_lost && !opt_.optimistic_indirect_pending) {
        ambiguous.push_back(
            {Reason::IndirectSignatureAmbiguous,
             "pending lost after join"});
    }
    // A prior non-structural call in this block clobbers the caller-saved
    // scratch registers (ecx/edx cannot still hold their entry values), so
    // the ABI entry-register definition below only applies before any call.
    bool call_before_in_block = false;
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if (insns_[j].op == Op::Call) {
            call_before_in_block = true;
            break;
        }
    }
    // The outer function's own ABI explicitly declares ecx/edx as entry
    // arguments: an unwritten register still holds a defined incoming value
    // and is a legitimate argument of the indirect callee rather than an
    // ambiguous inherited value.
    if (!target_reg_ecx && have_abi_ && abi_ != nullptr && abi_->ecx &&
        !call_before_in_block && !visible_reg_written_before(index, 1)) {
        out.ecx = true;
    }
    if (!target_reg_edx && have_abi_ && abi_ != nullptr && abi_->edx &&
        !call_before_in_block && !visible_reg_written_before(index, 2)) {
        out.edx = true;
    }
    // A dynamic tail jump's pending stack is the argument window. With no
    // pending stack and the jmp at entry, forward the caller's own declared
    // stack ABI (the `uses_entry_stack` emission path validates it).
    if (tail_jump && pending.empty()) {
        std::size_t caller_slots = 0;
        if (have_abi_ && abi_ != nullptr) {
            caller_slots = !abi_->stack_offsets.empty()
                               ? abi_->stack_offsets.size()
                               : abi_->stack_params.size();
        }
        if (caller_slots != 0) {
            const bool stack_neutral_prefix =
                index < esp_delta_known_.size() && esp_delta_known_[index] &&
                esp_delta_before_[index] == 0 &&
                index < unverified_sp_before_.size() &&
                !unverified_sp_before_[index];
            if (!stack_neutral_prefix) {
                ambiguous.push_back(
                    {Reason::IndirectSignatureAmbiguous,
                     "no pending stack args for tail jmp stack args " +
                         std::to_string(caller_slots)});
            } else if (caller_slots > 16) {
                unsupported.push_back(
                    {Reason::IndirectSignatureUnsupported,
                     "entry stack slots > 16"});
            } else {
                out.stack_args = static_cast<u8>(caller_slots);
            }
        }
    }
    // Same-slot conflicts apply only to fallback sites.
    if (has_abs_target &&
        std::binary_search(conflict_slots_.begin(), conflict_slots_.end(),
                           abs_target)) {
        ambiguous.push_back(
            {Reason::IndirectSignatureAmbiguous,
             "signature conflict at target slot " + detail::format_ea_upper(abs_target)});
    }
    const std::size_t arg_window = non_save_pending_count(pending);
    std::size_t effective_stack_args = arg_window;
    if (!tail_jump && !pending.empty()) {
        const std::size_t block_end = blocks_[block].end;
        const auto find_same_block_add_esp = [&](std::size_t call_idx,
                                                 std::size_t* words_out) -> bool {
            std::size_t words = 0;
            for (std::size_t k = call_idx + 1; k < block_end; ++k) {
                if (k < is_branch_target_.size() && is_branch_target_[k]) break;
                if (k < states_.size() && states_[k].manual_pre) break;
                const DecodedInsn& after = insns_[k];
                if (plain_add_esp_cleanup_delta(after, &words)) {
                    if (words_out != nullptr) *words_out = words;
                    return true;
                }
                if (k < states_.size() &&
                    (states_[k].clears_pending ||
                     states_[k].reserve_slots > 0)) {
                    break;
                }
                if (after.op == Op::Call || after.op == Op::Jmp ||
                    after.op == Op::Jcc || after.op == Op::Ret ||
                    after.op == Op::Push || after.op == Op::Pop ||
                    after.op == Op::Leave ||
                    after.branch != BranchKind::None ||
                    (after.visible_gpr_write_mask & gpr_bit(4)) != 0) {
                    break;
                }
            }
            return false;
        };
        const auto is_known_indirect_call = [&](std::size_t call_idx) -> bool {
            const DecodedInsn& c = insns_[call_idx];
            if (find_indirect_override(c.ea) != nullptr) return true;
            if (in_.target_index != nullptr &&
                call_idx < target_resolutions_.size()) {
                const TargetResolutionInfo& ti = target_resolutions_[call_idx];
                u32 slots = 0;
                std::string abi_detail;
                if (ti.resolution == TargetResolution::Import) {
                    const EmitImportContract* contract =
                        find_import_contract(ti.resolved_ea);
                    if (contract != nullptr &&
                        target_import_abi_usable(*contract, &slots,
                                                 &abi_detail)) {
                        return true;
                    }
                } else if (ti.resolution == TargetResolution::GroupFunction) {
                    bool required[6] = {false, false, false,
                                        false, false, false};
                    if (target_group_abi_usable(ti.resolved_ea, &slots,
                                                required, &abi_detail)) {
                        return true;
                    }
                }
            }
            std::size_t next_cleanup = 0;
            return find_same_block_add_esp(call_idx, &next_cleanup);
        };
        std::size_t cleanup_words = 0;
        const bool has_cleanup =
            find_same_block_add_esp(index, &cleanup_words);
        if (has_cleanup) {
            if (cleanup_words > pending.size()) {
                // Merged cdecl `add esp` cleanup: a preceding call in the same
                // basic block may have deferred its caller cleanup to this
                // `add esp` (e.g. `call r1; push..; call r2; add esp, N`).
                // Only accept when the local non-save push/reserve count across
                // the preceding uncleaned call(s) plus `pending.size()` matches
                // `cleanup_words` exactly.
                std::size_t merged_words = pending.size();
                std::size_t prev_calls = 0;
                const std::size_t block_begin = blocks_[block].begin;
                bool in_prev_call = false;
                for (std::size_t k = index; k > block_begin;) {
                    --k;
                    const DecodedInsn& prev = insns_[k];
                    if (k < states_.size() && states_[k].structural) {
                        continue;
                    }
                    if (k < states_.size() &&
                        (states_[k].manual_pre || states_[k].clears_pending)) {
                        break;
                    }
                    std::size_t prev_cleanup = 0;
                    if (plain_add_esp_cleanup_delta(prev, &prev_cleanup)) {
                        break;
                    }
                    if (prev.op == Op::Jmp || prev.op == Op::Jcc ||
                        prev.op == Op::Ret || prev.op == Op::Leave ||
                        (prev.branch != BranchKind::None &&
                         prev.op != Op::Call)) {
                        break;
                    }
                    if (prev.op == Op::Call) {
                        in_prev_call = true;
                        ++prev_calls;
                    } else if (in_prev_call) {
                        if (k < states_.size() && states_[k].reserve_slots > 0) {
                            merged_words += states_[k].reserve_slots;
                        } else if (prev.op == Op::Push &&
                                   !(k < states_.size() &&
                                     states_[k].save_push)) {
                            ++merged_words;
                        }
                    }
                    if (k < is_branch_target_.size() &&
                        is_branch_target_[k]) {
                        break;
                    }
                }
                if (prev_calls > 0 && merged_words == cleanup_words) {
                    effective_stack_args = pending.size();
                    out.stack_args = static_cast<u8>(
                        pending.size() > 255 ? 255 : pending.size());
                } else {
                    ambiguous.push_back(
                        {Reason::IndirectSignatureAmbiguous,
                         "add esp cleanup " + std::to_string(cleanup_words) +
                             " exceeds pending stack args " +
                             std::to_string(pending.size())});
                }
            } else {
                effective_stack_args = cleanup_words;
                out.stack_args = static_cast<u8>(
                    cleanup_words > 255 ? 255 : cleanup_words);
            }
        } else {
            // Rule C1: without same-block `add esp` evidence, allow natural
            // consumption of all pending slots unless another unresolved
            // indirect call follows in the same basic block (only `push` and
            // esp-preserving instructions may sit between them) AND either:
            //   1. the first call's return value (eax) flows into the next
            //      call's pushed args or target/register reads, or
            //   2. `arg_window` exceeds the local pushes/reserved arg slots
            //      set up immediately before the first call.
            // With zero pending arg window there is no argument window for
            // the next unresolved call to borrow; skip the C1 forward scan.
            if (arg_window > 0) {
                u8 taint = gpr_bit(0);  // eax return value of call A
                bool ret_feeds_next = false;
                for (std::size_t j = index + 1; j < block_end; ++j) {
                    if (j < is_branch_target_.size() && is_branch_target_[j]) break;
                    if (j < states_.size() &&
                        (states_[j].manual_pre || states_[j].clears_pending ||
                         states_[j].reserve_slots > 0)) {
                        break;
                    }
                    const DecodedInsn& next = insns_[j];
                    if (next.op == Op::Call) {
                        if (next.branch == BranchKind::Direct) break;
                        if (is_known_indirect_call(j)) break;
                        if (ret_feeds_next ||
                            (next.gpr_read_mask & taint) != 0) {
                            if (!opt_.optimistic_indirect_pending) {
                                ambiguous.push_back(
                                    {Reason::IndirectSignatureAmbiguous,
                                     "consecutive unresolved indirect calls: return "
                                     "value flows into next call (next @" +
                                         detail::format_ea_upper(next.ea) + ")"});
                            }
                            break;
                        }
                        std::size_t local_push = 0;
                        const std::size_t block_begin = blocks_[block].begin;
                        for (std::size_t k = index; k > block_begin;) {
                            --k;
                            if (k < states_.size() && states_[k].structural) {
                                // Reserve sub esp slots are real local
                                // argument pushes for the C1 window. The
                                // structural early-continue used to hide
                                // this dead branch (EspSlot is not counted:
                                // an address slot is not a local push).
                                if (states_[k].reserve_slots > 0) {
                                    local_push += states_[k].reserve_slots;
                                }
                                continue;
                            }
                            const DecodedInsn& prev = insns_[k];
                            if (prev.op == Op::Call || prev.op == Op::Jmp ||
                                prev.op == Op::Jcc || prev.op == Op::Ret ||
                                prev.op == Op::Leave ||
                                prev.branch != BranchKind::None) {
                                break;
                            }
                            if (k < states_.size() &&
                                (states_[k].manual_pre ||
                                 states_[k].clears_pending)) {
                                break;
                            }
                            if (k < states_.size() &&
                                states_[k].reserve_slots > 0) {
                                local_push += states_[k].reserve_slots;
                            } else if (prev.op == Op::Push) {
                                ++local_push;
                            }
                            if (k < is_branch_target_.size() &&
                                is_branch_target_[k]) {
                                break;
                            }
                        }
                        std::size_t phi_prefix = 0;
                        const std::size_t window_begin =
                            arg_window <= pending.size()
                                ? pending.size() - arg_window
                                : 0;
                        for (std::size_t p = window_begin; p < pending.size();
                             ++p) {
                            if (pending[p].kind == PendingRef::Kind::Phi) {
                                ++phi_prefix;
                            } else {
                                break;
                            }
                        }
                        // Fresh inherited pending: only a single reachable
                        // predecessor whose pending refs were all created in
                        // that block (Push / EspSlot) with no Op::Call after
                        // any origin. Joins (even with identical pending)
                        // and pending-crossing calls get zero credit.
                        std::size_t fresh_inherited = 0;
                        if (!pending_lost && block < pending_in_.size()) {
                            std::size_t reachable_preds = 0;
                            std::size_t only_pred = kNpos;
                            if (block < block_preds_.size()) {
                                for (const std::size_t pred :
                                     block_preds_[block]) {
                                    if (pred >= blocks_.size() ||
                                        !blocks_[pred].reachable ||
                                        is_noreturn_block_end(pred)) {
                                        continue;
                                    }
                                    ++reachable_preds;
                                    only_pred = pred;
                                }
                            }
                            if (reachable_preds == 1 && only_pred != kNpos) {
                                const std::size_t pred_begin =
                                    blocks_[only_pred].begin;
                                const std::size_t pred_end =
                                    blocks_[only_pred].end;
                                bool all_fresh = true;
                                for (const PendingRef& ref :
                                     pending_in_[block]) {
                                    std::size_t origin = kNpos;
                                    if (ref.kind == PendingRef::Kind::Push) {
                                        origin = ref.push_index;
                                    } else if (ref.kind ==
                                               PendingRef::Kind::EspSlot) {
                                        if (ref.esp_alloc_index <
                                            esp_slot_allocs_.size()) {
                                            origin =
                                                esp_slot_allocs_
                                                    [ref.esp_alloc_index]
                                                        .sub_index;
                                        }
                                    } else {
                                        // Reserve / Phi / Reuse: fail closed.
                                        all_fresh = false;
                                        break;
                                    }
                                    if (origin == kNpos ||
                                        origin < pred_begin ||
                                        origin >= pred_end) {
                                        all_fresh = false;
                                        break;
                                    }
                                    bool call_after = false;
                                    const std::size_t scan_end =
                                        std::min(pred_end, insns_.size());
                                    for (std::size_t j = origin + 1;
                                         j < scan_end; ++j) {
                                        if (insns_[j].op == Op::Call) {
                                            call_after = true;
                                            break;
                                        }
                                    }
                                    if (call_after) {
                                        all_fresh = false;
                                        break;
                                    }
                                }
                                if (all_fresh) {
                                    fresh_inherited = non_save_pending_count(
                                        pending_in_[block]);
                                }
                            }
                        }
                        if (!opt_.optimistic_indirect_pending &&
                            arg_window >
                                local_push + phi_prefix + fresh_inherited) {
                            ambiguous.push_back(
                                {Reason::IndirectSignatureAmbiguous,
                                 "consecutive unresolved indirect calls: pending "
                                 "window exceeds local pushes (next @" +
                                     detail::format_ea_upper(next.ea) + ")"});
                        }
                        break;
                    }
                    if (next.op == Op::Jmp || next.op == Op::Jcc ||
                        next.op == Op::Ret || next.op == Op::Leave ||
                        next.op == Op::Pop ||
                        next.branch != BranchKind::None ||
                        (next.visible_gpr_write_mask & gpr_bit(4)) != 0) {
                        break;
                    }
                    if (next.op == Op::Push) {
                        if ((next.gpr_read_mask & taint) != 0) {
                            ret_feeds_next = true;
                        }
                        continue;
                    }
                    const bool is_zeroing_xor =
                        next.op == Op::Xor && next.operand_count == 2 &&
                        next.operands[0].kind == OperandKind::Reg &&
                        next.operands[1].kind == OperandKind::Reg &&
                        next.operands[0].reg.cls == RegClass::Gpr32 &&
                        next.operands[1].reg.cls == RegClass::Gpr32 &&
                        next.operands[0].reg.index == next.operands[1].reg.index;
                    if (is_zeroing_xor) {
                        taint = static_cast<u8>(
                            taint & ~gpr_bit(next.operands[0].reg.index));
                    } else if (next.gpr_write_mask != 0) {
                        const u8 writes =
                            static_cast<u8>(next.gpr_write_mask & ~gpr_bit(4));
                        if ((next.gpr_read_mask & taint) != 0) {
                            taint = static_cast<u8>(taint | writes);
                        } else {
                            taint = static_cast<u8>(taint & ~writes);
                        }
                    }
                }
            }
        }
    }
    for (std::size_t k = 0; k < effective_stack_args; ++k) {
        const PendingRef& p = pending[pending.size() - 1 - k];
        const u8 w = pending_width(p);
        if (w != 32) {
            unsupported.push_back(
                {Reason::IndirectSignatureUnsupported,
                 "pending push @" + detail::format_ea_upper(pending_origin_ea(p)) + " width " +
                     std::to_string(w) + " != 32"});
        }
    }
    if (effective_stack_args > kMaxInferredStackArgs) {
        unsupported.push_back(
            {Reason::IndirectSignatureUnsupported,
             "pending stack args " + std::to_string(effective_stack_args) +
                 " > " + std::to_string(kMaxInferredStackArgs)});
    }
    // R1: a block-head/join call is exempt from the ambiguity gate only when
    // it has exactly one reachable predecessor, is not a tail jump, did not
    // lose pending across a join, and the *final* inferred signature (after
    // ABI entry backfill and add-esp cleanup) is all-zero.  The decision uses
    // the final `out` fields, never the pre-backfill `cand` values.
    if (block_head_ambiguous) {
        std::size_t reachable_preds = 0;
        if (block < block_preds_.size()) {
            for (const std::size_t pred : block_preds_[block]) {
                if (pred < blocks_.size() && blocks_[pred].reachable &&
                    !is_noreturn_block_end(pred)) {
                    ++reachable_preds;
                }
            }
        }
        const bool block_head_exempt =
            !tail_jump && !pending_lost && reachable_preds == 1 &&
            !out.ecx && !out.edx && out.stack_args == 0;
        if (block_head_exempt) {
            ambiguous.erase(ambiguous.begin() + block_head_ambiguous_pos);
        }
    }

    if (!unsupported.empty() || !ambiguous.empty()) {
        out.ok = false;
        std::string detail;
        const auto append = [&](const std::string& text) {
            if (!detail.empty()) detail += "; ";
            detail += text;
        };
        if (!unsupported.empty()) {
            out.status = IndirectStatus::ManualUnsupported;
            out.reason = unsupported.front().first;
            for (const auto& entry : unsupported) append(entry.second);
        } else {
            out.status = IndirectStatus::ManualAmbiguous;
            out.reason = ambiguous.front().first;
        }
        if (!ambiguous.empty()) {
            for (const auto& entry : ambiguous) append(entry.second);
        }
        out.detail = detail;
        return out;
    }
    out.ok = true;
    out.status = IndirectStatus::AutoInferred;
    out.reason = Reason::OpUnsupported;
    return out;
}

void Lowerer::infer_indirect_call(std::size_t index, std::size_t block,
                                  const std::vector<PendingRef>& pending,
                                  bool pending_lost,
                                  std::size_t reliable_suffix_len,
                                  IndirectPlan* plan) {
    const DecodedInsn& insn = insns_[index];
    plan->valid = true;
    const bool target_attempted = in_.target_index != nullptr;
    plan->target_attempted = target_attempted;
    TargetResolutionInfo target_info;
    if (index < target_resolutions_.size()) {
        target_info = target_resolutions_[index];
    }
    plan->target_resolution = target_info.resolution;
    plan->target_identity = target_info.token;
    plan->resolved_ea = target_info.resolved_ea;
    plan->has_target_slot = target_info.has_slot;
    plan->target_slot = target_info.slot_ea;
    plan->target_detail = target_info.detail;
    plan->return_kind = resolved_target_return_kind(target_info);
    if (target_info.resolution == TargetResolution::GroupFunction &&
        group_abi_st0(target_info.resolved_ea)) {
        plan->live = false;
        plan->target_abi_usable = false;
        plan->status = IndirectStatus::ManualUnsupported;
        plan->reason = Reason::IndirectSignatureUnsupported;
        plan->detail =
            "target requires a hidden st0 argument; indirect st0 calls are "
            "unsupported";
        plan->note = plan->detail;
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = plan->detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }
    const auto push_width = [&](const PendingRef& p) -> u8 {
        return pending_width(p);
    };
    std::string target_detail;
    const bool target_ok = indirect_target_ok(
        insn, &plan->target_expr, &plan->target_kind, &target_detail,
        &plan->has_abs_target, &plan->abs_target);
    plan->target_ea = plan->has_abs_target ? plan->abs_target : 0;

    const bool target_is_reg =
        insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32;
    const u8 target_reg = target_is_reg ? insn.operands[0].reg.index : 255;

    const CallSiteCandidate cand =
        call_site_candidates(index, block, pending);
    plan->ecx = cand.ecx;
    plan->edx = cand.edx;
    plan->stack_args = cand.stack_args;

    const IndirectOverride* ov = find_indirect_override(insn.ea);
    if (ov != nullptr) {
        plan->has_override = true;
        plan->ecx = ov->ecx;
        plan->edx = ov->edx;
        plan->eax = ov->eax;
        plan->ebx = ov->ebx;
        plan->esi = ov->esi;
        plan->edi = ov->edi;
        plan->stack_args = ov->stack_args;
        if (ov->return_kind != abi::ReturnKind::Unknown) {
            plan->return_kind = ov->return_kind;
        }
        plan->note = ov->note;
        plan->abi_source = TargetAbiSource::Override;
        // Validate the override (fail closed; the driver exits non-zero).
        std::string err;
        if (!target_ok) {
            err = "target unsupported: " + target_detail;
        } else if (ov->stack_args > pending.size()) {
            err = "stack_args " + std::to_string(ov->stack_args) +
                  " exceeds pending " + std::to_string(pending.size());
        } else {
            for (std::size_t k = 0; k < ov->stack_args; ++k) {
                const PendingRef& p = pending[pending.size() - 1 - k];
                const u8 w = push_width(p);
                if (w != 32) {
                    err = "selected stack arg push @" +
                          detail::format_ea_upper(pending_origin_ea(p)) + " width " +
                          std::to_string(w) + " != 32";
                    break;
                }
            }
        }
        if (!err.empty()) {
            plan->live = false;
            plan->status = IndirectStatus::ManualUnsupported;
            plan->reason = target_ok ? Reason::IndirectSignatureUnsupported
                                     : Reason::IndirectTargetUnsupported;
            plan->detail = err;
            plan->note = ov->note.empty() ? err : ov->note + "; " + err;
            result_.override_errors.push_back("override @" + detail::format_ea_upper(insn.ea) +
                                              ": " + err);
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan->target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan->reason;
            rec.detail = err;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            return;
        }
        plan->live = true;
        plan->status = IndirectStatus::AutoOverride;
        plan->reason = Reason::OpUnsupported;
        return;
    }

    // Target form / read plan failure (order: override, form, target, fallback).
    if (!target_ok) {
        plan->live = false;
        plan->status = IndirectStatus::ManualUnsupported;
        plan->reason = Reason::IndirectTargetUnsupported;
        plan->detail = target_detail;
        plan->note = target_detail;
        if (!target_attempted || !target_info.form_resolvable) {
            plan->abi_source = TargetAbiSource::CallSiteInfer;
        } else {
            plan->abi_source = TargetAbiSource::None;
        }
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = plan->detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }

    // Multiple concrete targets: manual_ambiguous; no call-site fallback.
    if (target_attempted &&
        target_info.resolution == TargetResolution::MultipleCandidates) {
        plan->live = false;
        plan->status = IndirectStatus::ManualAmbiguous;
        plan->reason = Reason::IndirectTargetAmbiguous;
        plan->detail = "target value has multiple candidates";
        plan->note.clear();
        plan->abi_source = TargetAbiSource::None;
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = plan->detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }

    const bool target_known =
        target_attempted &&
        (target_info.resolution == TargetResolution::Import ||
         target_info.resolution == TargetResolution::GroupFunction ||
         target_info.resolution == TargetResolution::CodeOutsideGroups);
    if (target_known) {
        u32 slots = 0;
        bool required[6] = {false, false, false, false, false, false};
        std::string abi_detail;
        bool usable = false;
        bool contract_varargs = false;
        if (target_info.resolution == TargetResolution::Import) {
            const EmitImportContract* contract =
                find_import_contract(target_info.resolved_ea);
            if (contract == nullptr) {
                abi_detail = "contract=not_provided";
            } else {
                usable = target_import_abi_usable(*contract, &slots,
                                                  &abi_detail);
                contract_varargs = contract->is_cdecl_varargs;
            }
            plan->abi_source = usable ? TargetAbiSource::ImportContract
                                      : TargetAbiSource::None;
        } else if (target_info.resolution ==
                   TargetResolution::GroupFunction) {
            usable = target_group_abi_usable(target_info.resolved_ea, &slots,
                                             required, &abi_detail);
            plan->abi_source =
                usable ? TargetAbiSource::GroupAbi : TargetAbiSource::None;
        } else {
            abi_detail =
                "target ABI unavailable: target is outside the group ABI table";
            plan->abi_source = TargetAbiSource::None;
        }
        plan->target_abi_usable = usable;
        const auto add_target_slot = [&](std::string* text) {
            if (plan->has_abs_target || !target_info.has_slot) return;
            const std::string prefix =
                "target_slot=" + detail::format_ea_upper(target_info.slot_ea);
            if (text->empty()) {
                *text = prefix;
            } else {
                *text = prefix + "; " + *text;
            }
        };
        if (!usable) {
            plan->live = false;
            plan->status = IndirectStatus::ManualUnsupported;
            plan->reason = Reason::IndirectTargetAbiUnavailable;
            std::string detail = abi_detail;
            add_target_slot(&detail);
            plan->detail = detail;
            plan->note = detail;
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan->target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan->reason;
            rec.detail = plan->detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            return;
        }
        u8 required_mask = 0;
        for (std::size_t i = 0; i < 6; ++i) {
            if (required[i]) required_mask |= gpr_bit(kValueGprs[i]);
        }
        bool mismatch = false;
        std::string mismatch_detail =
            "target stack slots=" + std::to_string(slots) +
            " pending=" + std::to_string(pending.size());
        const auto append = [&](const std::string& text) {
            if (!mismatch_detail.empty()) mismatch_detail += "; ";
            mismatch_detail += text;
        };
        if (pending_lost) {
            // Narrow the join-taint veto to the argument window the target
            // actually consumes: a fixed-arity target only reads the top
            // `slots` pending entries. Pushes made in this block after the
            // tainted join are reliable, so when the whole window lies inside
            // that reliable suffix the call's arguments are intact. cdecl
            // varargs consumes all pending (contract `slots` is only the
            // fixed prefix), so it stays fail-closed on any taint.
            const bool window_unreliable =
                contract_varargs || pending.size() < slots ||
                slots > reliable_suffix_len;
            if (window_unreliable) {
                mismatch = true;
                append("pending lost after join");
            }
        }
        // cdecl varargs argument window: the top contiguous non-save-like
        // pending segment. A save-like prefix below it is not an argument.
        const std::size_t varargs_arg_window =
            contract_varargs ? non_save_pending_count(pending)
                             : pending.size();
        if (contract_varargs) {
            // cdecl varargs: the top contiguous non-save-like pending segment
            // is the call argument window; the contract stack_slots is only
            // the fixed parameter prefix.
            if (varargs_arg_window < slots) mismatch = true;
            if (varargs_arg_window > 255) {
                mismatch = true;
                append("pending stack args " +
                       std::to_string(varargs_arg_window) + " > 255");
            }
        } else if (pending.size() < slots) {
            // R1: a target-known stdcall consumes only the top `slots` pending
            // pushes.  Surplus pending pushes below them are pre-positioned
            // outer-call arguments retained for a later call in this block
            // (save-like save pushes are structural and already excluded from
            // pending by mark_save_pairs()).
            mismatch = true;
        }
        const std::size_t width_check_count =
            contract_varargs
                ? varargs_arg_window
                : std::min<std::size_t>(pending.size(), slots);
        for (std::size_t k = 0; k < width_check_count; ++k) {
            const PendingRef& p = pending[pending.size() - 1 - k];
            const u8 w = push_width(p);
            if (w != 32) {
                mismatch = true;
                append("pending push @" + detail::format_ea_upper(pending_origin_ea(p)) +
                       " width " + std::to_string(w) + " != 32");
            }
        }
        for (std::size_t i = 0; i < 6; ++i) {
            if (!required[i]) continue;
            const u8 reg = kValueGprs[i];
            if (target_register_available(index, reg,
                                          target_is_reg ? target_reg : 255,
                                          target_is_reg)) {
                continue;
            }
            mismatch = true;
            if (target_is_reg && reg == target_reg) {
                append("target requires " + std::string(detail::value_gpr32_name(reg)) +
                       " (target register)");
            } else {
                append("target requires " + std::string(detail::value_gpr32_name(reg)) +
                       " (unavailable)");
            }
        }
        plan->extra_ignored =
            target_extra_ignored(index, required_mask,
                                 target_is_reg ? target_reg : 255,
                                 target_is_reg);
        const auto set_target_signature = [&]() {
            plan->eax = required[0];
            plan->ecx = required[1];
            plan->edx = required[2];
            plan->ebx = required[3];
            plan->esi = required[4];
            plan->edi = required[5];
            plan->stack_args = static_cast<u8>(
                contract_varargs ? varargs_arg_window : slots);
        };
        plan->live = true;
        set_target_signature();
        if (indirect_caller_cleanup_call(index, *plan) &&
            pending.size() > plan->stack_args) {
            mismatch = true;
            append("caller-cleanup surplus pending not supported");
        }
        if (mismatch) {
            plan->live = false;
            plan->status = IndirectStatus::ManualUnsupported;
            plan->reason = Reason::IndirectTargetArgsMismatch;
            set_target_signature();
            add_target_slot(&mismatch_detail);
            plan->detail = mismatch_detail;
            plan->note = mismatch_detail;
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan->target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan->reason;
            rec.detail = plan->detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            return;
        }
        plan->status = IndirectStatus::AutoInferred;
        plan->reason = Reason::OpUnsupported;
        std::string note_detail;
        add_target_slot(&note_detail);
        plan->note = note_detail;
        plan->detail = note_detail;
        return;
    }

    // Fallback: target Unresolved / NotAttempted (or target index disabled).
    // Shared call-site signature inference (also used by dynamic indirect
    // tail jumps).
    plan->abi_source = TargetAbiSource::CallSiteInfer;
    const CallSiteSignature sig = infer_call_site_signature(
        index, block, pending, pending_lost, false, plan->has_abs_target,
        plan->abs_target);
    plan->ecx = sig.ecx;
    plan->edx = sig.edx;
    plan->stack_args = sig.stack_args;
    if (!sig.ok) {
        plan->live = false;
        plan->status = sig.status;
        plan->reason = sig.reason;
        plan->detail = sig.detail;
        plan->note = sig.detail;
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = sig.detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }

    plan->live = true;
    plan->status = IndirectStatus::AutoInferred;
    plan->reason = Reason::OpUnsupported;
}

void Lowerer::analyze_indirect_calls() {
    if (pending_in_.size() != blocks_.size()) {
        indirect_plans_.assign(insns_.size(), IndirectPlan{});
        pending_lost_at_.assign(insns_.size(), false);
        analyze_call_target_definitions();
        return;
    }
    // Target-register must-def depends on call return kinds (including
    // resolved indirect plans), and inference depends on that mask: iterate
    // until the mask is a fixed point. A final bounded pass is fail-closed.
    indirect_plans_.assign(insns_.size(), IndirectPlan{});
    pending_lost_at_.assign(insns_.size(), false);
    analyze_call_target_definitions();
    constexpr std::size_t kMaxTargetDefPasses = 8;
    for (std::size_t target_pass = 0;
         target_pass <= kMaxTargetDefPasses; ++target_pass) {
        if (target_pass == kMaxTargetDefPasses) {
            call_target_def_before_.assign(insns_.size(), 0);
        }
        indirect_plans_.assign(insns_.size(), IndirectPlan{});
        pending_lost_at_.assign(insns_.size(), false);
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
        std::vector<PendingRef> pending = pending_in_[b];
        bool lost = b < pending_lost_.size() && pending_lost_[b];
        // Slots at block entry are reliable iff the entry is untainted; every
        // push below appends one more reliable suffix slot and every pop or
        // clear consumes reliable slots from the top.
        std::size_t reliable = lost ? 0 : pending.size();
        const auto consume = [&](std::size_t k) {
            reliable = reliable > k ? reliable - k : 0;
        };
        // Caller-cleanup residual slots created in this block (bottom-to-top).
        // Only direct CleanupOwner::Caller calls produce reactivatable slots;
        // indirect/inferred slots still sit on the guest stack and therefore
        // block reactivation of an older direct slot above them.
        std::vector<CleanupSlot> cleanup;
        std::size_t tentative_top_words = 0;
        const auto reactivate_reuse = [&](std::size_t index) {
            if (index >= states_.size() || states_[index].manual_pre) return;
            const DecodedInsn& insn = insns_[index];
            for (u8 k = 0; k < insn.operand_count; ++k) {
                const Operand& operand = insn.operands[k];
                u8 width = 0;
                if (!esp_relative_pending_write_shape(insn, operand, &width)) {
                    continue;
                }
                const std::size_t off =
                    static_cast<std::size_t>(operand.mem.disp / 4);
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
                reliable = pending.size();
            }
        };
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& insn = insns_[i];
            if (states_[i].structural) {
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    const std::size_t before = pending.size();
                    append_esp_slot_refs(pending, esp_it->second);
                    reliable += pending.size() - before;
                    tentative_top_words = 0;
                } else if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    bool ok = false;
                    if (plain_add_esp_cleanup_delta(insn, &words)) {
                        if (tentative_top_words > 0) {
                            const std::size_t cleanup_first = std::min(
                                {words, tentative_top_words, cleanup.size()});
                            cleanup.resize(cleanup.size() - cleanup_first);
                            tentative_top_words -= cleanup_first;
                            words -= cleanup_first;
                        }
                        const std::size_t take =
                            std::min(words, pending.size());
                        if ((take == 0 ||
                             try_pop_pending_words(pending, take)) &&
                            words - take <= cleanup.size()) {
                            cleanup.resize(cleanup.size() - (words - take));
                            if (pending.empty()) lost = false;
                            consume(take);
                            ok = true;
                        }
                    }
                    if (!ok) {
                        pending.clear();
                        cleanup.clear();
                        tentative_top_words = 0;
                        lost = false;
                        reliable = 0;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    append_reserve_refs(pending, i);
                    reliable += states_[i].reserve_slots;
                    tentative_top_words = 0;
                }
                continue;
            }
            reactivate_reuse(i);
            if (insn.op == Op::Push) {
                pending.push_back(pending_ref_from_push(i));
                ++reliable;
                tentative_top_words = 0;
                continue;
            }
            if (insn.op == Op::Pop) {
                if (states_[i].manual_pre) {
                    cleanup.clear();
                    tentative_top_words = 0;
                    continue;
                }
                if (!pending.empty()) {
                    pending.pop_back();
                    consume(1);
                    continue;
                }
                if (!cleanup.empty()) {
                    u8 reg = 0xFF;
                    if (is_plain_r32_pop(insn, &reg) && reg <= 2) {
                        const CleanupSlot slot = cleanup.back();
                        const bool concrete =
                            !slot.incoming && !slot.ambiguous &&
                            !slot.tentative &&
                            (slot.push_index != kNpos ||
                             (slot.phi_block != kNpos &&
                              slot.phi_slot != kNpos));
                        if (concrete || register_dead_after(i, reg)) {
                            cleanup.pop_back();
                            if (tentative_top_words > 0) --tentative_top_words;
                        }
                    }
                }
                continue;
            }
            if (insn.op == Op::Call) {
                pending_lost_at_[i] = lost;
                if (insn.branch != BranchKind::Direct) {
                    IndirectPlan plan;
                    infer_indirect_call(i, b, pending, lost, reliable, &plan);
                    indirect_plans_[i] = plan;
                    const IndirectOverride* ov =
                        find_indirect_override(insn.ea);
                    if (ov != nullptr) {
                        std::size_t popped = 0;
                        for (u8 k = 0; k < ov->stack_args && !pending.empty();
                             ++k) {
                            pending.pop_back();
                            ++popped;
                        }
                        consume(popped);
                        tentative_top_words = 0;
                    } else if (plan.live) {
                        const std::size_t take = std::min<std::size_t>(
                            plan.stack_args, pending.size());
                        const bool varargs_keep_all =
                            indirect_varargs_keep_all(plan, pending);
                        if (!varargs_keep_all &&
                            indirect_caller_cleanup_call(i, plan) &&
                            pending.size() == plan.stack_args) {
                            bool ok = true;
                            for (const PendingRef& ref : pending) {
                                if (ref.kind != PendingRef::Kind::Push ||
                                    ref.push_index >= insns_.size() ||
                                    insns_[ref.push_index].op != Op::Push ||
                                    states_[ref.push_index].structural ||
                                    states_[ref.push_index].manual_pre ||
                                    push_width_at(ref.push_index) != 32) {
                                    ok = false;
                                    break;
                                }
                            }
                            if (ok) {
                                for (const PendingRef& ref : pending) {
                                    CleanupSlot slot;
                                    slot.push_index = ref.push_index;
                                    cleanup.push_back(slot);
                                }
                            }
                            tentative_top_words = 0;
                        } else if (plan.live && !plan.has_override &&
                                   plan.status ==
                                       IndirectStatus::AutoInferred &&
                                   plan.abi_source ==
                                       TargetAbiSource::CallSiteInfer) {
                            for (std::size_t k = pending.size() - take;
                                 k < pending.size(); ++k) {
                                CleanupSlot slot;
                                slot.tentative = true;
                                const PendingRef& ref = pending[k];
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
                            tentative_top_words += take;
                        } else {
                            tentative_top_words = 0;
                        }
                        if (!varargs_keep_all) {
                            for (std::size_t k = 0; k < take; ++k) {
                                pending.pop_back();
                            }
                            consume(take);
                        }
                    } else {
                        pending.clear();
                        cleanup.clear();
                        tentative_top_words = 0;
                        lost = false;
                        reliable = 0;
                    }
                } else {
                    const guest_ea target =
                        insn.branch_target ? *insn.branch_target : 0;
                    const CallGate gate = evaluate_call_gate(
                        i, target, pending.size(),
                        pending_ref_all_32(pending));
                    const DirectPendingEffect effect =
                        direct_pending_effect(i, gate, pending.size());
                    if (effect == DirectPendingEffect::PopSlots) {
                        tentative_top_words = 0;
                        if (!try_pop_pending_words(pending, gate.slots)) {
                            pending.clear();
                            cleanup.clear();
                            reliable = 0;
                        } else {
                            consume(gate.slots);
                        }
                    } else if (effect == DirectPendingEffect::ClearAll) {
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
                        reliable = 0;
                    }
                    lost = false;
                }
                continue;
            }
            if (states_[i].manual_pre) {
                cleanup.clear();
            }
            if (insn.op == Op::Jmp) {
                // Record join-tainted pending state at the jmp site too: a
                // tail entry-fill must not treat a truncated pending stack as
                // absent. Internal jumps keep flowing through the block.
                pending_lost_at_[i] = lost;
                if (insn.branch == BranchKind::Direct && insn.branch_target &&
                    block_for_start(*insn.branch_target) != kNpos) {
                    continue;
                }
                pending.clear();
                lost = false;
                reliable = 0;
                continue;
            }
            if (insn.op == Op::Jcc) continue;
            if (insn.op == Op::Ret) {
                lost = false;
                continue;
            }
        }
        }
        if (target_pass == kMaxTargetDefPasses) break;
        const std::vector<u8> used = call_target_def_before_;
        analyze_call_target_definitions();
        if (call_target_def_before_ == used) break;
    }
}

// Task5: classify a non-direct jmp as an indirect tail jump. Only a plain
// 32-bit legacy `jmp r32` (value GPR) or a non-indexed 32-bit memory target
// is eligible. Indexed SIB forms (`FF 24 ...`, switch jump tables) and every
// prefixed / segment-relative / non-32-bit form are rejected here and keep
// the legacy "indirect jump not lowered" manual detail.
bool Lowerer::indirect_tail_jump_shape(const DecodedInsn& insn,
                                       std::string* expr,
                                       std::string* target_kind, bool* has_abs,
                                       guest_ea* abs_ea,
                                       std::string* detail) const {
    *has_abs = false;
    *abs_ea = 0;
    expr->clear();
    *target_kind = "unknown";
    const auto fail = [&](const std::string& text) {
        if (detail != nullptr) *detail = text;
        return false;
    };
    if (insn.op != Op::Jmp || insn.branch == BranchKind::Direct) {
        return fail("not an indirect jump");
    }
    if (insn.operand_count != 1) {
        return fail("indirect tail jump operand count " +
                    std::to_string(insn.operand_count));
    }
    if (insn.legacy_prefix_count != 0 || insn.rep != 0 || insn.lock ||
        insn.seg_override != SegOverride::None ||
        insn.operand_size_override || insn.address_size_override ||
        insn.has_other_prefix ||
        insn.encoding != InstructionEncoding::Legacy ||
        insn.address_width_bits != 32) {
        return fail("indirect tail jump prefix or encoding unsupported");
    }
    const Operand& operand = insn.operands[0];
    if (insn.branch == BranchKind::IndirectMem) {
        if (operand.kind != OperandKind::Mem) {
            return fail("indirect tail jump memory target operand");
        }
        const MemOperand& mem = operand.mem;
        if (mem.has_index) {
            return fail(
                "indexed jump table (switch) not an indirect tail call");
        }
        if (mem.address_width_bits != 32) {
            return fail("indirect tail jump address width " +
                        std::to_string(mem.address_width_bits) + " != 32");
        }
        if (mem.has_base &&
            (mem.base.cls != RegClass::Gpr32 ||
             !is_value_gpr_index(mem.base.index))) {
            return fail(
                "indirect tail jump memory target base is not a value GPR");
        }
    } else if (insn.branch != BranchKind::IndirectReg) {
        return fail("unsupported indirect branch kind");
    }
    std::string inner_detail;
    if (!indirect_target_ok(insn, expr, target_kind, &inner_detail, has_abs,
                            abs_ea)) {
        return fail(inner_detail);
    }
    if (*has_abs) {
        // Keep the exact expression spelling used by the historical IAT path.
        *expr = "rt::rd32(" + detail::format_u32_literal(static_cast<u32>(*abs_ea)) + ")";
    }
    return true;
}

bool Lowerer::entry_iat_stack_args_ok(u32 slots, std::string* detail) const {
    const auto fail = [&](const std::string& text) {
        if (detail != nullptr) *detail = text;
        return false;
    };
    if (abi_ == nullptr || !abi_->generated) {
        return fail("entry stack ABI unavailable");
    }
    if (slots == 0) return true;
    if (slots > 16) return fail("entry stack slots > 16");
    bool saw_list = false;
    if (!abi_->stack_offsets.empty()) {
        saw_list = true;
        if (abi_->stack_offsets.size() != slots) {
            return fail("entry stack_offsets count " +
                        std::to_string(abi_->stack_offsets.size()) +
                        " != " + std::to_string(slots));
        }
        for (std::size_t k = 0; k < slots; ++k) {
            if (abi_->stack_offsets[k] != static_cast<u32>(k) * 4u) {
                return fail("entry stack_offsets not contiguous 0,4,...");
            }
        }
    }
    if (!abi_->stack_params.empty()) {
        saw_list = true;
        if (abi_->stack_params.size() != slots) {
            return fail("entry stack_params count " +
                        std::to_string(abi_->stack_params.size()) + " != " +
                        std::to_string(slots));
        }
        std::vector<std::pair<u32, u8>> params;
        params.reserve(abi_->stack_params.size());
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            params.emplace_back(arg.stack_off, arg.width_bits);
        }
        std::sort(params.begin(), params.end());
        for (std::size_t k = 0; k < params.size(); ++k) {
            if (params[k].first != static_cast<u32>(k) * 4u) {
                return fail("entry stack_params not contiguous 0,4,...");
            }
            if (params[k].second != 32) {
                return fail("entry stack param width " +
                            std::to_string(params[k].second) + " != 32");
            }
        }
    }
    if (!saw_list) return fail("entry stack ABI has no stack parameters");
    return true;
}

u8 Lowerer::push_width_at(std::size_t push_index) const {
    const DecodedInsn& pi = insns_[push_index];
    if (pi.operand_count != 0) return pi.operands[0].width_bits;
    return pi.stack_width_bits;
}

// One proof for the entry-stack tail-jump window, shared by
// infer_call_site_signature (tail branch), analyze_indirect_tail_jumps
// (prepare_stack) and emit_tail_call (uses_entry_stack).
//
// The standard `push ebp; mov ebp, esp ... pop ebp` frame is folded away
// first, so only the body between them is checked. The legacy Mov whitelist
// is kept verbatim (32-bit GPR destination other than esp, and ebp only
// while the frame is not folded). For 0x004534F0-shaped virtual tail
// dispatchers, flags-only Cmp/Test, a Jcc whose target stays inside the
// function, and Nop are also neutral: they neither write memory nor write a
// GPR/ESP/EBP. Every other instruction is rejected, including call/ret/
// leave/int control transfers, memory writes, and writes to ESP/EBP. The
// Task5: generalized indirect tail-jump analysis. Runs after
// analyze_indirect_calls() and before compute_push_usage() (the pending
// materialization accounting for live plans lives there). The pending/lost
// block simulation below is the historical IAT-tail-jump simulation with the
// candidate test generalized from `FF 25 abs` to every recognized indirect
// jmp form.
void Lowerer::analyze_indirect_tail_jumps() {
    tail_jump_plans_.assign(insns_.size(), IndirectTailJumpPlan{});
    unverified_sp_before_.assign(insns_.size() + 1, false);
    if (pending_in_.size() != blocks_.size()) return;
    // A tail jump after a stack-pointer adjustment is semantically unsafe for
    // direct typed resolve_fn lowering unless the adjustment is a verified
    // standard epilogue restore (leave / mov esp,ebp / epilogue pop), which
    // restores the entry stack before the jump. Any other add/sub esp,leave,
    // mov esp,ebp, ... before the jmp fails closed.
    const auto standard_epilogue_restore = [&](std::size_t k) {
        if (k >= states_.size() || k >= insns_.size()) return false;
        if (!states_[k].clears_pending || !states_[k].structural) return false;
        if (!frame_recognized()) return false;
        const abi::BodyFrameKind frame = in_.facts->frame;
        if (frame != abi::BodyFrameKind::StandardEbp &&
            frame != abi::BodyFrameKind::EhEbp) {
            return false;
        }
        const DecodedInsn& previous = insns_[k];
        return previous.op == Op::Leave || previous.op == Op::Pop ||
               is_mov_esp_ebp(previous) || is_lea_esp_ebp_neg(previous);
    };
    // Forward OR over the reachable CFG: an unverified stack-pointer
    // adjustment poisons only the instructions reachable through it, not the
    // rest of the linear EA stream (out-of-line retn short-circuits must not
    // taint an unrelated tail jmp that happens to have a higher EA).
    std::vector<bool> sp_state_in(blocks_.size(), false);
    std::vector<bool> sp_state_out(blocks_.size(), false);
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            if (!blocks_[b].reachable) continue;
            bool in = false;
            for (const std::size_t pred : block_preds_[b]) {
                if (pred < blocks_.size() && blocks_[pred].reachable &&
                    sp_state_out[pred]) {
                    in = true;
                }
            }
            bool cur = in;
            for (std::size_t k = blocks_[b].begin; k < blocks_[b].end; ++k) {
                cur = cur ||
                      (states_[k].clears_pending &&
                       !standard_epilogue_restore(k));
            }
            if (cur != sp_state_out[b]) {
                sp_state_out[b] = cur;
                changed = true;
            }
            sp_state_in[b] = in;
        }
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        bool cur = sp_state_in[b];
        for (std::size_t k = blocks_[b].begin; k < blocks_[b].end; ++k) {
            unverified_sp_before_[k] = cur;
            cur = cur ||
                  (states_[k].clears_pending &&
                   !standard_epilogue_restore(k));
        }
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        std::vector<PendingRef> pending = pending_in_[b];
        bool lost = b < pending_lost_.size() && pending_lost_[b];
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& insn = insns_[i];
            if (states_[i].structural) {
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    append_esp_slot_refs(pending, esp_it->second);
                } else if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    if (plain_add_esp_cleanup_delta(insn, &words) &&
                        try_pop_pending_words(pending, words)) {
                        if (pending.empty()) lost = false;
                    } else {
                        pending.clear();
                        lost = false;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    append_reserve_refs(pending, i);
                }
                continue;
            }
            if (insn.op == Op::Push) {
                pending.push_back(pending_ref_from_push(i));
                continue;
            }
            if (insn.op == Op::Pop) {
                if (states_[i].manual_pre) continue;
                if (!pending.empty()) pending.pop_back();
                continue;
            }
            if (insn.op == Op::Call) {
                if (insn.branch != BranchKind::Direct) {
                    const IndirectPlan call_plan =
                        i < indirect_plans_.size() ? indirect_plans_[i]
                                                   : IndirectPlan{};
                    const IndirectOverride* ov =
                        find_indirect_override(insn.ea);
                    if (ov != nullptr) {
                        for (u8 k = 0; k < ov->stack_args && !pending.empty();
                             ++k) {
                            pending.pop_back();
                        }
                    } else if (call_plan.live) {
                        if (!indirect_varargs_keep_all(call_plan, pending)) {
                            const std::size_t take = std::min<std::size_t>(
                                call_plan.stack_args, pending.size());
                            for (std::size_t k = 0; k < take; ++k) {
                                pending.pop_back();
                            }
                        }
                    } else {
                        pending.clear();
                        lost = false;
                    }
                } else {
                    const guest_ea target =
                        insn.branch_target ? *insn.branch_target : 0;
                    const CallGate gate = evaluate_call_gate(
                        i, target, pending.size(),
                        pending_ref_all_32(pending));
                    const DirectPendingEffect effect =
                        direct_pending_effect(i, gate, pending.size());
                    if (effect == DirectPendingEffect::PopSlots) {
                        if (!try_pop_pending_words(pending, gate.slots)) {
                            pending.clear();
                        }
                    } else if (effect == DirectPendingEffect::ClearAll) {
                        pending.clear();
                    }
                    lost = false;
                }
                continue;
            }
            if (insn.op == Op::Jmp) {
                if (insn.branch == BranchKind::Direct && insn.branch_target &&
                    block_for_start(*insn.branch_target) != kNpos) {
                    continue;
                }
                if (i < switch_plans_.size() && switch_plans_[i].valid) {
                    // Recognized switch: an internal multi-successor branch,
                    // never an indirect tail jump. Keep pending intact for
                    // propagation along the switch's CFG edges.
                    continue;
                }
                std::string target_expr;
                std::string target_kind;
                std::string shape_detail;
                bool has_abs = false;
                guest_ea abs_ea = 0;
                if (!indirect_tail_jump_shape(insn, &target_expr, &target_kind,
                                              &has_abs, &abs_ea,
                                              &shape_detail)) {
                    // Not a recognized form (indexed switch table, prefixed,
                    // non-32-bit, ...): keep the legacy manual detail.
                    if (insn.branch != BranchKind::Direct &&
                        shape_detail.find("indexed") != std::string::npos) {
                        IndirectTailJumpPlan rejected;
                        rejected.detail = shape_detail;
                        tail_jump_plans_[i] = rejected;
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }
                IndirectTailJumpPlan plan;
                plan.recognized = true;
                plan.target_expr = target_expr;
                plan.target_kind = target_kind;
                plan.has_abs_slot = has_abs;
                plan.slot = abs_ea;
                plan.target_ea = has_abs ? abs_ea : 0;
                plan.reason = Reason::IndirectJump;
                plan.status = IndirectStatus::ManualUnsupported;
                TargetResolutionInfo target_info;
                if (i < target_resolutions_.size()) {
                    target_info = target_resolutions_[i];
                }
                plan.target_resolution = target_info.resolution;
                plan.resolved_ea = target_info.resolved_ea;
                plan.target_identity = target_info.token;
                plan.target_detail = target_info.detail;
                if (!has_abs && target_info.resolved_ea != 0) {
                    plan.target_ea = target_info.resolved_ea;
                }
                const bool target_is_reg = target_kind == "reg";
                u8 target_reg = 255;
                if (target_is_reg) {
                    target_reg = insn.operands[0].reg.index;
                }
                const auto finish_manual = [&](const std::string& text) {
                    plan.live = false;
                    plan.consumes_pending = false;
                    plan.uses_entry_stack = false;
                    plan.detail = text;
                    if (plan.note.empty()) plan.note = text;
                    tail_jump_plans_[i] = plan;
                };
                const auto caller_declares = [&](u8 reg) -> bool {
                    if (!have_abi_ || abi_ == nullptr) return false;
                    switch (reg) {
                        case 0: return abi_->eax;
                        case 1: return abi_->ecx;
                        case 2: return abi_->edx;
                        case 3: return abi_->ebx;
                        case 6: return abi_->esi;
                        case 7: return abi_->edi;
                        default: return false;
                    }
                };
                // A register parameter is usable only when the caller ABI
                // declares it (the wrapper has that parameter) or a visible
                // full 32-bit definition precedes the jmp in this block. The
                // jmp r32 target register is never an argument by itself.
                const auto reg_available = [&](u8 reg) -> bool {
                    if (!is_value_gpr_index(reg)) return false;
                    if (target_is_reg && reg == target_reg) return false;
                    if (caller_declares(reg)) return true;
                    return register_defined_in_block(i, reg);
                };
                const auto override_selects = [&](const IndirectOverride& ov,
                                                  u8 reg) -> bool {
                    switch (reg) {
                        case 0: return ov.eax;
                        case 1: return ov.ecx;
                        case 2: return ov.edx;
                        case 3: return ov.ebx;
                        case 6: return ov.esi;
                        case 7: return ov.edi;
                        default: return false;
                    }
                };
                // Shared stack-argument window validation: exact pending
                // count/width, or the entry-stack window after an ESP-return
                // proof. Returns false after recording the manual detail.
                const auto prepare_stack = [&]() -> bool {
                    if (lost) {
                        finish_manual("pending lost after join");
                        return false;
                    }
                    if (!pending.empty()) {
                        if (pending.size() != plan.stack_args) {
                            finish_manual(
                                "pending stack args " +
                                std::to_string(pending.size()) +
                                " != tail jmp stack args " +
                                std::to_string(plan.stack_args));
                            return false;
                        }
                        for (const PendingRef& p : pending) {
                            const u8 w = pending_width(p);
                            if (w != 32) {
                                finish_manual("pending push @" +
                                              detail::format_ea_upper(pending_origin_ea(p)) +
                                              " width " +
                                              std::to_string(w) + " != 32");
                                return false;
                            }
                        }
                        plan.consumes_pending = plan.stack_args > 0;
                        return true;
                    }
                    if (plan.stack_args == 0) return true;
                    const bool stack_neutral_prefix =
                        i < esp_delta_known_.size() && esp_delta_known_[i] &&
                        esp_delta_before_[i] == 0 &&
                        i < unverified_sp_before_.size() &&
                        !unverified_sp_before_[i];
                    if (!stack_neutral_prefix) {
                        finish_manual(
                            "no pending stack args for tail jmp stack args " +
                            std::to_string(plan.stack_args));
                        return false;
                    }
                    std::string stack_detail;
                    if (!entry_iat_stack_args_ok(plan.stack_args,
                                                 &stack_detail)) {
                        finish_manual(stack_detail);
                        return false;
                    }
                    plan.uses_entry_stack = true;
                    return true;
                };

                const IndirectOverride* ov = find_indirect_override(insn.ea);
                if (ov != nullptr) {
                    plan.has_override = true;
                    plan.ecx = ov->ecx;
                    plan.edx = ov->edx;
                    plan.eax = ov->eax;
                    plan.ebx = ov->ebx;
                    plan.esi = ov->esi;
                    plan.edi = ov->edi;
                    plan.stack_args = ov->stack_args;
                    plan.note = ov->note;
                    plan.abi_source = TargetAbiSource::Override;
                    std::string err;
                    if (target_is_reg && override_selects(*ov, target_reg)) {
                        err = "override selects target register " +
                              std::string(detail::value_gpr32_name(target_reg)) +
                              " as argument";
                    }
                    // A static Import site's slot holds the real imported
                    // function pointer, not a materialized resolve_fn handle
                    // (dynamic shim / COM token / guest entry). An override
                    // there would emit a resolve_fn call that must abort at
                    // runtime, so the override is rejected fail-closed.
                    if (err.empty() &&
                        plan.target_resolution == TargetResolution::Import) {
                        err =
                            "override on static import tail jmp site is not supported";
                    }
                    if (err.empty() && ov->stack_args > 16) {
                        err = "override stack_args " +
                              std::to_string(ov->stack_args) + " > 16";
                    }
                    if (err.empty()) {
                        int regs = (ov->ecx ? 1 : 0) + (ov->edx ? 1 : 0) +
                                   (ov->eax ? 1 : 0) + (ov->ebx ? 1 : 0) +
                                   (ov->esi ? 1 : 0) + (ov->edi ? 1 : 0);
                        if (regs + static_cast<int>(ov->stack_args) >
                            static_cast<int>(
                                ::age::runtime::dynamic_dispatch::
                                    kSignatureTagMaxArgs)) {
                            err = "override signature has more than " +
                                  std::to_string(
                                      ::age::runtime::dynamic_dispatch::
                                          kSignatureTagMaxArgs) +
                                  " arguments";
                        }
                    }
                    if (err.empty()) {
                        static constexpr std::array<u8, 6> kRegs = {
                            1, 2, 0, 3, 6, 7};
                        for (const u8 reg : kRegs) {
                            if (!override_selects(*ov, reg)) continue;
                            if (!reg_available(reg)) {
                                err = std::string(
                                          "override selects unavailable register ") +
                                      detail::value_gpr32_name(reg);
                                break;
                            }
                        }
                    }
                    if (err.empty()) {
                        const abi::ReturnKind caller_kind =
                            effective_return_kind(caller_return_kind());
                        if (caller_kind != abi::ReturnKind::U32) {
                            finish_manual(
                                "override tail jmp requires u32 caller return kind");
                        } else if (unverified_sp_before_[i]) {
                            finish_manual(
                                "stack pointer adjusted before tail jmp");
                        } else if (!prepare_stack()) {
                            // prepare_stack already recorded the manual plan.
                        } else {
                            plan.return_kind = abi::ReturnKind::U32;
                            plan.live = true;
                            plan.status = IndirectStatus::AutoOverride;
                            plan.reason = Reason::OpUnsupported;
                            plan.detail.clear();
                            tail_jump_plans_[i] = plan;
                        }
                    } else {
                        finish_manual(err);
                        plan.note =
                            ov->note.empty() ? err : ov->note + "; " + err;
                        tail_jump_plans_[i] = plan;
                        result_.override_errors.push_back(
                            "override @" + detail::format_ea_upper(insn.ea) + ": " + err);
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }

                // Priority 2: statically resolvable target (import contract
                // or generated group ABI).
                if (in_.target_index == nullptr && plan.has_abs_slot) {
                    // contracts='-' compatibility: an absolute FF 25 target
                    // keeps the historical missing-contract detail. Dynamic
                    // register/memory targets fall through to call-site
                    // signature inference below (no static resolution exists
                    // without the target index).
                    finish_manual("import contracts not provided");
                    pending.clear();
                    lost = false;
                    continue;
                }
                if (plan.target_resolution ==
                    TargetResolution::MultipleCandidates) {
                    finish_manual("target value has multiple candidates");
                    pending.clear();
                    lost = false;
                    continue;
                }
                if (plan.target_resolution == TargetResolution::Import) {
                    const guest_ea import_slot = target_info.resolved_ea;
                    const EmitImportContract* contract =
                        find_import_contract(import_slot);
                    if (contract == nullptr) {
                        finish_manual(
                            "import contract not provided for slot " +
                            detail::format_ea_upper(import_slot));
                    } else if (contract->is_cdecl_varargs) {
                        finish_manual("cdecl varargs tail jmp not supported");
                    } else {
                        u32 slots = 0;
                        std::string abi_detail;
                        if (!target_import_abi_usable(*contract, &slots,
                                                      &abi_detail)) {
                            finish_manual(
                                abi_detail.empty()
                                    ? std::string("target ABI unavailable")
                                    : "target ABI unavailable: " + abi_detail);
                        } else if (target_abs_slot_written(import_slot)) {
                            finish_manual("absolute slot written in function");
                        } else if (unverified_sp_before_[i]) {
                            finish_manual(
                                "stack pointer adjusted before tail jmp");
                        } else {
                            plan.stack_args = static_cast<u8>(slots);
                            plan.return_kind = abi::ReturnKind::U32;
                            plan.target_abi_usable = true;
                            plan.abi_source = TargetAbiSource::ImportContract;
                            if (!prepare_stack()) {
                                // prepare_stack recorded the manual plan.
                            } else if (effective_return_kind(
                                           caller_return_kind()) !=
                                       abi::ReturnKind::U32) {
                                finish_manual(
                                    "tail call return kind mismatch: caller=" +
                                    std::string(abi::return_kind_name(
                                        effective_return_kind(
                                            caller_return_kind()))) +
                                    " callee=u32");
                            } else {
                                plan.live = true;
                                plan.status = IndirectStatus::AutoInferred;
                                plan.reason = Reason::OpUnsupported;
                                plan.detail.clear();
                                if (plan.note.empty()) {
                                    plan.note = plan.target_identity;
                                }
                                tail_jump_plans_[i] = plan;
                            }
                        }
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }
                if (plan.target_resolution ==
                    TargetResolution::GroupFunction) {
                    u32 slots = 0;
                    bool required[6] = {false, false, false,
                                        false, false, false};
                    std::string abi_detail;
                    if (!target_group_abi_usable(target_info.resolved_ea,
                                                 &slots, required,
                                                 &abi_detail)) {
                        finish_manual(abi_detail.empty()
                                          ? std::string("target ABI unavailable")
                                          : abi_detail);
                    } else if (unverified_sp_before_[i]) {
                        finish_manual(
                            "stack pointer adjusted before tail jmp");
                    } else if (group_abi_st0(target_info.resolved_ea)) {
                        finish_manual(
                            "target requires a hidden st0 argument; indirect st0 tail jmps are unsupported");
                    } else if (abi_ != nullptr &&
                               resolution_st0_inputs(*abi_) != 0) {
                        finish_manual(
                            "caller has a hidden st0 argument; indirect st0 tail jmps are unsupported");
                    } else {
                        const TargetInfo target =
                            resolve_target(target_info.resolved_ea);
                        if (target.abi == nullptr) {
                            finish_manual(
                                "target ABI unavailable: no ABI resolution");
                        } else {
                            plan.eax = required[0];
                            plan.ecx = required[1];
                            plan.edx = required[2];
                            plan.ebx = required[3];
                            plan.esi = required[4];
                            plan.edi = required[5];
                            plan.stack_args = static_cast<u8>(slots);
                            plan.target_abi_usable = true;
                            plan.abi_source = TargetAbiSource::GroupAbi;
                            static constexpr std::array<u8, 6> kRegs = {
                                1, 2, 0, 3, 6, 7};
                            std::string reg_err;
                            for (const u8 reg : kRegs) {
                                bool needs = false;
                                switch (reg) {
                                    case 0: needs = required[0]; break;
                                    case 1: needs = required[1]; break;
                                    case 2: needs = required[2]; break;
                                    case 3: needs = required[3]; break;
                                    case 6: needs = required[4]; break;
                                    case 7: needs = required[5]; break;
                                    default: break;
                                }
                                if (!needs) continue;
                                if (reg_available(reg)) continue;
                                reg_err =
                                    std::string("target requires ") +
                                    detail::value_gpr32_name(reg) +
                                    (target_is_reg && reg == target_reg
                                         ? " (target register)"
                                         : " (unavailable)");
                                break;
                            }
                            const abi::ReturnKind callee_kind =
                                effective_return_kind(
                                    target.abi->return_kind);
                            const abi::ReturnKind caller_kind =
                                effective_return_kind(caller_return_kind());
                            if (!reg_err.empty()) {
                                finish_manual(reg_err);
                            } else if (callee_kind != caller_kind) {
                                finish_manual(
                                    "tail call return kind mismatch: caller=" +
                                    std::string(abi::return_kind_name(
                                        caller_kind)) +
                                    " callee=" +
                                    std::string(abi::return_kind_name(
                                        callee_kind)));
                            } else if (!prepare_stack()) {
                                // prepare_stack recorded the manual plan.
                            } else {
                                plan.return_kind = callee_kind;
                                plan.live = true;
                                plan.status = IndirectStatus::AutoInferred;
                                plan.reason = Reason::OpUnsupported;
                                plan.detail.clear();
                                if (plan.note.empty()) {
                                    plan.note = plan.target_identity;
                                }
                                tail_jump_plans_[i] = plan;
                            }
                        }
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }
                // Priority 3: shared call-site signature inference for
                // unresolved dynamic targets (the same rules as unresolved
                // indirect calls). Absolute memory slots keep the historical
                // IAT diagnostics: an import slot holds a real shim pointer
                // that must not be fed to resolve_fn as a handle.
                if (!plan.has_abs_slot) {
                    const CallSiteSignature sig =
                        infer_call_site_signature(i, b, pending, lost, true,
                                                  false, 0);
                    plan.ecx = sig.ecx;
                    plan.edx = sig.edx;
                    plan.stack_args = sig.stack_args;
                    if (!sig.ok) {
                        finish_manual(sig.detail);
                        plan.status = sig.status;
                        tail_jump_plans_[i] = plan;
                    } else if (unverified_sp_before_[i]) {
                        finish_manual(
                            "stack pointer adjusted before tail jmp");
                    } else if (!prepare_stack()) {
                        // prepare_stack recorded the manual plan.
                    } else {
                        plan.abi_source = TargetAbiSource::CallSiteInfer;
                        plan.return_kind =
                            effective_return_kind(caller_return_kind());
                        plan.live = true;
                        plan.status = IndirectStatus::AutoInferred;
                        plan.reason = Reason::OpUnsupported;
                        plan.detail.clear();
                        tail_jump_plans_[i] = plan;
                    }
                } else if (find_import_contract(plan.slot) == nullptr &&
                           target_info.detail.find("written") ==
                               std::string::npos) {
                    finish_manual("import contract not provided for slot " +
                                  detail::format_ea_upper(plan.slot));
                } else if (!target_info.detail.empty()) {
                    finish_manual(
                        "target unresolved (" + target_info.detail +
                        "); no signature override for indirect tail jmp");
                } else {
                    finish_manual(
                        "target unresolved and no signature override for indirect tail jmp");
                }
                pending.clear();
                lost = false;
                continue;
            }
            if (insn.op == Op::Jcc) continue;
            if (insn.op == Op::Ret) {
                lost = false;
                continue;
            }
        }
    }
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
