#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

CallGate Lowerer::evaluate_call_gate(std::size_t index, guest_ea target,
                                     std::size_t pending_count,
                                     bool pending_all_32,
                                     std::size_t non_save_count) const {
    CallGate gate;
    const DecodedInsn& insn = insns_[index];
    if (insn.op == Op::Call && insn.branch != BranchKind::Direct) {
        // An absolute IAT-slot call (`call [slot]`) is an indirect call at
        // the instruction level, but a cdecl-varargs import contract gives
        // its pending flow an argument window: the top contiguous
        // non-save-like segment. A save-like prefix below the window keeps
        // the call KeepAll so the caller's add esp owns the window.
        if (insn.branch == BranchKind::IndirectMem &&
            insn.operand_count == 1) {
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Mem && op.width_bits == 32) {
                const MemOperand& mem = op.mem;
                const bool absolute =
                    !mem.has_base && !mem.has_index &&
                    mem.address_width_bits == 32 &&
                    !is_fsgs_segment(mem.segment) &&
                    !is_fsgs_segment(insn.seg_override);
                if (absolute) {
                    const guest_ea slot = static_cast<guest_ea>(
                        static_cast<u32>(mem.has_disp ? mem.disp : 0));
                    const EmitImportContract* contract =
                        find_import_contract(slot);
                    if (contract != nullptr &&
                        contract->is_cdecl_varargs &&
                        contract->state == ImportContractState::VarArgs) {
                        gate.kind = CallGate::Kind::LiveImport;
                        gate.target.kind = TargetKind::Import;
                        gate.target.slot_ea = slot;
                        const std::size_t arg_window =
                            non_save_count == kNpos ? pending_count
                                                    : non_save_count;
                        gate.import_arg_window = arg_window;
                        gate.import_varargs_keep_all =
                            pending_count > arg_window;
                        return gate;
                    }
                }
            }
        }
        gate.kind = CallGate::Kind::Gated;
        gate.reason = Reason::IndirectCall;
        gate.detail = "indirect call not lowered";
        return gate;
    }
    if (target == 0) {
        gate.kind = CallGate::Kind::Gated;
        gate.reason = Reason::UnknownTarget;
        gate.detail = "direct call has no target";
        return gate;
    }
    const TargetInfo info = resolve_target(target);
    gate.target = info;
    if (info.kind == TargetKind::Import) {
        gate.kind = CallGate::Kind::LiveImport;
        return gate;
    }
    if (info.kind == TargetKind::Typed && info.abi != nullptr) {
        gate.slots = callee_stack_slots(*info.abi);
        if (!call_gate_reliable(*info.abi)) {
            gate.kind = CallGate::Kind::Gated;
            gate.reason = Reason::CalleeAbiUnsupported;
            std::string detail = "callee signature unreliable";
            const std::string blocking = blocking_unknown_reasons(*info.abi);
            if (!blocking.empty()) {
                detail += " unknown_reasons=" + blocking;
            }
            if (info.abi->width_unconfirmed) detail += " width_unconfirmed";
            if (info.abi->type_unconfirmed) detail += " type_unconfirmed";
            if (!info.abi->unsupported_reason.empty()) {
                detail += " unsupported_reason=" + info.abi->unsupported_reason;
            }
            gate.detail = detail;
            return gate;
        }
        const std::vector<u32> offsets = callee_stack_offsets(*info.abi);
        bool contiguous = offsets.size() == gate.slots;
        if (contiguous) {
            for (std::size_t k = 0; k < offsets.size(); ++k) {
                if (offsets[k] != static_cast<u32>(k) * 4u) {
                    contiguous = false;
                    break;
                }
            }
        }
        if (!contiguous) {
            gate.kind = CallGate::Kind::Gated;
            gate.reason = Reason::CallArgsMismatch;
            std::string detail = "sparse stack offsets [";
            for (std::size_t k = 0; k < offsets.size(); ++k) {
                if (k != 0) detail += ",";
                detail += std::to_string(offsets[k]);
            }
            detail += "] (declared slots " + std::to_string(gate.slots) +
                      ", pending " + std::to_string(pending_count) + ")";
            gate.detail = detail;
            return gate;
        }
        const std::size_t effective_pending =
            (non_save_count != kNpos && non_save_count < pending_count &&
             gate.slots <= non_save_count)
                ? non_save_count
                : pending_count;
        if (effective_pending < gate.slots) {
            // Verified variadic minimum fixed arity: the trailing declared
            // slots are the address-taken variadic home slot(s); a caller may
            // omit them while it still supplies the fixed prefix. Only the
            // Caller-cleanup ret-imm-0 shape is eligible, and only when the
            // pending stack is not tainted by a join (a truncated pending
            // stack must stay fail-closed instead of being zero-filled).
            const u32 min_fixed = info.abi->varargs_min_fixed_slots;
            const bool varargs_prefix =
                min_fixed != 0 && min_fixed < gate.slots &&
                effective_pending >= min_fixed &&
                info.abi->cleanup == abi::CleanupOwner::Caller &&
                info.abi->ret_imm_bytes == 0 && info.abi->ret_imm_unique &&
                !info.abi->no_ret && !info.abi->st0 &&
                info.abi->st0_inputs == 0 &&
                index < pending_lost_at_.size() && !pending_lost_at_[index];
            if (!varargs_prefix) {
                gate.kind = CallGate::Kind::Gated;
                gate.reason = Reason::CallArgsMismatch;
                gate.detail = "pending stack args " +
                              std::to_string(effective_pending) +
                              " != declared slots " +
                              std::to_string(gate.slots);
                gate.missing_stack_only = true;
                return gate;
            }
        }
        if (effective_pending > gate.slots) {
            const bool direct_call =
                insn.op == Op::Call && insn.branch == BranchKind::Direct;
            // A Double-returning callee may also take surplus outer pending
            // slots: the x87 result is orthogonal to the integer stack effect
            // (Caller cleanup keeps outer slots, Callee cleanup pops only its
            // own declared slots).
            const bool kind_ok =
                !info.abi->st0 ||
                (gate.slots == 0 && typed_surplus_abi_ok(*info.abi, 0));
            if (!direct_call || !pending_all_32 ||
                effective_pending > 256 || !kind_ok ||
                !typed_surplus_abi_ok(*info.abi, gate.slots)) {
                gate.kind = CallGate::Kind::Gated;
                gate.reason = Reason::CallArgsMismatch;
                gate.detail = "pending stack args " +
                              std::to_string(effective_pending) +
                              " > declared slots " +
                              std::to_string(gate.slots) +
                              " (surplus not allowed)";
                return gate;
            }
        }
        gate.kind = CallGate::Kind::LiveTyped;
        return gate;
    }
    gate.kind = CallGate::Kind::Gated;
    gate.reason = info.kind == TargetKind::Unsupported
                      ? (info.reason == Reason::OpUnsupported
                             ? Reason::CalleeAbiUnsupported
                             : info.reason)
                      : Reason::UnknownTarget;
    gate.detail = info.detail;
    if (info.abi != nullptr) gate.slots = callee_stack_slots(*info.abi);
    return gate;
}

DirectPendingEffect Lowerer::direct_pending_effect(
    std::size_t index, const CallGate& gate,
    std::size_t pending_count) const {
    if (index >= states_.size() || index >= insns_.size()) {
        return DirectPendingEffect::ClearAll;
    }
    if (states_[index].manual_pre) return DirectPendingEffect::ClearAll;
    if (insns_[index].op != Op::Call) return DirectPendingEffect::ClearAll;
    if (gate.kind == CallGate::Kind::LiveImport &&
        gate.import_varargs_keep_all) {
        return DirectPendingEffect::KeepAll;
    }
    if (gate.kind != CallGate::Kind::LiveTyped ||
        gate.target.abi == nullptr) {
        return DirectPendingEffect::ClearAll;
    }
    const abi::BodyAbiResolution& abi = *gate.target.abi;
    if (abi.cleanup == abi::CleanupOwner::Callee) {
        // A zero-slot callee cleans up nothing: retaining the pending stack
        // is a no-op (Popping 0 words fails and would clear outer pushes).
        if (gate.slots == 0) return DirectPendingEffect::KeepAll;
        return DirectPendingEffect::PopSlots;
    }
    if (abi.cleanup == abi::CleanupOwner::Caller) {
        if (pending_count > gate.slots) {
            return DirectPendingEffect::KeepAll;
        }
        // A zero-stack-slot caller-cleanup call (including intrinsics such as
        // __ftol2_sse that consume ST0 only) consumes no stack memory and
        // leaves existing retired cleanup slots intact.
        if (gate.slots == 0 && abi.ret_imm_bytes == 0 && !abi.no_ret) {
            return DirectPendingEffect::KeepAll;
        }
        return DirectPendingEffect::ClearAll;
    }
    return DirectPendingEffect::ClearAll;
}

bool Lowerer::indirect_varargs_keep_all(
    const IndirectPlan& plan, const std::vector<PendingRef>& pending) const {
    if (!plan.live || plan.has_override) return false;
    if (plan.target_resolution != TargetResolution::Import) return false;
    if (plan.abi_source != TargetAbiSource::ImportContract) return false;
    const EmitImportContract* contract =
        find_import_contract(plan.resolved_ea);
    if (contract == nullptr || !contract->is_cdecl_varargs ||
        contract->state != ImportContractState::VarArgs) {
        return false;
    }
    return pending.size() > non_save_pending_count(pending);
}

void Lowerer::emit_pending_merge_edge(std::size_t from, std::size_t to,
                                      std::string& code,
                                      const std::string& indent) {
    if (to >= pending_merge_join_.size() || !pending_merge_join_[to]) return;
    // An unreachable block's emitted goto is dead code, not a real CFG edge:
    // it must not turn a live merge join into a manual spot.
    if (from < blocks_.size() &&
        (!blocks_[from].reachable || is_noreturn_block_end(from))) {
        return;
    }
    const std::size_t n = pending_merge_arity_[to];
    bool ready = pending_.size() == n;
    if (ready) {
        for (std::size_t i = 0; i < n; ++i) {
            if (pending_[i].value.empty()) {
                ready = false;
                break;
            }
        }
    }
    if (!ready) {
        // Fail closed: never emit a bare assignment of an unmaterialized slot.
        const guest_ea at_ea =
            from < blocks_.size() && blocks_[from].end > blocks_[from].begin
                ? insns_[blocks_[from].end - 1].ea
                : 0;
        const std::string detail =
            "pending merge edge cannot materialize slot";
        std::set<std::size_t> seen_origins;
        bool emitted_trap = false;
        for (const PendingEntry& entry : pending_) {
            for (const std::size_t origin : entry.origins) {
                if (!seen_origins.insert(origin).second) continue;
                const PendingEntry src = pending_from_index(origin);
                add_spot(src.push_ea, src.length, src.mnemonic,
                         Reason::PushCrossBlock, detail + " @" + detail::format_ea_upper(at_ea),
                         src.op_class, src.form, "placeholder");
                emit_manual_marker(code, src.push_ea, src.mnemonic,
                                   Reason::PushCrossBlock);
                mark_primary(src.push_ea);
                emit_manual_trap(code, src.push_ea, src.mnemonic,
                                 Reason::PushCrossBlock);
                emitted_trap = true;
            }
        }
        if (!emitted_trap) {
            const std::size_t last_index =
                from < blocks_.size() && blocks_[from].end > blocks_[from].begin
                    ? blocks_[from].end - 1
                    : kNpos;
            const std::string mnemonic =
                last_index != kNpos ? insns_[last_index].mnemonic
                                    : std::string("-");
            const u8 length =
                last_index != kNpos ? insns_[last_index].length : 0;
            add_spot(at_ea, length, mnemonic, Reason::PushCrossBlock, detail,
                     "gp", "edge", "placeholder");
            emit_manual_marker(code, at_ea, mnemonic, Reason::PushCrossBlock);
            if (last_index != kNpos) mark_primary(at_ea);
            emit_manual_trap(code, at_ea, mnemonic, Reason::PushCrossBlock);
        }
        // Do not clear the shared pending_ state: a failing edge (for example
        // the true branch of a jcc) must not change the other branch's state.
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        code += indent + pending_phi_name(blocks_[to].start, i) + " = " +
                pending_[i].value + ";\n";
    }
}

void Lowerer::clear_pending_with_spots(guest_ea at_ea,
                                       const std::string& detail,
                                       std::string& code) {
    std::set<std::size_t> seen_origins;
    for (const PendingEntry& entry : pending_) {
        if (entry.is_addr_slot) continue;
        for (const std::size_t origin : entry.origins) {
            if (!seen_origins.insert(origin).second) continue;
            const PendingEntry src = pending_from_index(origin);
            add_spot(src.push_ea, src.length, src.mnemonic,
                     Reason::PushCrossBlock, detail + " @" + detail::format_ea_upper(at_ea),
                     src.op_class, src.form, "placeholder");
            emit_manual_marker(code, src.push_ea, src.mnemonic,
                               Reason::PushCrossBlock);
            mark_primary(src.push_ea);
            emit_manual_trap(code, src.push_ea, src.mnemonic,
                             Reason::PushCrossBlock);
        }
    }
    pending_.clear();
}

std::vector<std::string> Lowerer::live_typed_arguments(
    const abi::BodyAbiResolution& abi, std::string* va_setup) {
    std::vector<std::string> args;
    const auto add_reg = [&](bool present, const char* name) {
        if (present) args.push_back(name);
    };
    add_reg(abi.ecx, "ecx");
    add_reg(abi.edx, "edx");
    add_reg(abi.eax, "eax");
    add_reg(abi.ebx, "ebx");
    add_reg(abi.esi, "esi");
    add_reg(abi.edi, "edi");
    std::vector<abi::BodyStackArg> params = abi.stack_params;
    if (params.empty()) {
        for (const u32 offset : abi.stack_offsets) {
            abi::BodyStackArg param;
            param.stack_off = offset;
            param.width_bits = 32;
            params.push_back(param);
        }
    }
    std::sort(params.begin(), params.end(),
              [](const abi::BodyStackArg& a, const abi::BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    params.erase(
        std::unique(params.begin(), params.end(),
                    [](const abi::BodyStackArg& a,
                       const abi::BodyStackArg& b) {
                        return a.stack_off == b.stack_off;
                    }),
        params.end());
    const std::size_t n = pending_.size();
    const u32 min_fixed = abi.varargs_min_fixed_slots;
    for (const abi::BodyStackArg& param : params) {
        const u32 k = param.stack_off / 4u;
        const u32 width = param.width_bits == 0 ? 32u : param.width_bits;
        if (width == 64 && !param.width_unconfirmed) {
            if (k + 1 < n) {
                const std::string low =
                    pending_entry_value_expr(pending_[n - 1 - k]);
                const std::string high =
                    pending_entry_value_expr(pending_[n - 1 - (k + 1)]);
                args.push_back(
                    "((static_cast<std::uint64_t>(" + high + ") << 32) | "
                    "static_cast<std::uint64_t>(" + low + "))");
            } else if (min_fixed != 0 && k >= min_fixed) {
                args.push_back("0x0000000000000000ull");
            } else {
                args.push_back(std::string());
            }
            continue;
        }
        if (min_fixed != 0 && k == min_fixed) {
            if (n > min_fixed) {
                std::string elems;
                bool all_present = true;
                for (std::size_t vi = min_fixed; vi < n; ++vi) {
                    const std::string expr =
                        pending_entry_value_expr(pending_[n - 1 - vi]);
                    if (expr.empty()) {
                        all_present = false;
                        break;
                    }
                    if (!elems.empty()) elems += ", ";
                    elems += expr;
                }
                if (!all_present) {
                    args.push_back(std::string());
                    continue;
                }
                const std::string va_name =
                    "va_args_" + std::to_string(va_args_counter_++);
                if (va_setup != nullptr) {
                    *va_setup += kIndent + "alignas(16) std::uint32_t " +
                                 va_name + "[" +
                                 std::to_string(n - min_fixed) + "] = { " +
                                 elems + " };\n";
                }
                args.push_back("rt::addr32(" + va_name + ")");
            } else {
                args.push_back("0x00000000u");
            }
            continue;
        }
        if (k < n) {
            args.push_back(pending_entry_value_expr(pending_[n - 1 - k]));
        } else if (min_fixed != 0 && k >= min_fixed) {
            // A variadic call may omit its trailing home slot(s): the callee
            // body keeps the declared parameter, so pass a zero placeholder.
            // (The gate only admits this when pending >= min_fixed and the
            // pending stack is not join-tainted.)
            args.push_back("0x00000000u");
        } else {
            args.push_back(std::string());
        }
    }
    return args;
}

void Lowerer::record_gate_diagnostics(const TargetInfo& target,
                                      guest_ea site_ea, u8 site_length,
                                      const std::string& mnemonic,
                                      std::string& code) {
    if (target.abi == nullptr) return;
    const std::vector<u32> offsets = callee_stack_offsets(*target.abi);
    const u32 slots = callee_stack_slots(*target.abi);
    const std::size_t n = pending_.size();
    for (const u32 offset : offsets) {
        const u32 k = offset / 4u;
        if (k >= n) {
            add_spot(site_ea, site_length, mnemonic, Reason::CallArgMissing,
                     "missing stack argument at offset " +
                         std::to_string(offset) + " for call @" +
                         detail::format_ea_upper(site_ea),
                     "gp", "call", "placeholder");
            emit_manual_marker(code, site_ea, mnemonic,
                               Reason::CallArgMissing);
        }
    }
    if (n > slots) {
        const std::size_t surplus = n - slots;
        std::set<std::size_t> seen_origins;
        for (std::size_t j = 0; j < surplus; ++j) {
            for (const std::size_t origin : pending_[j].origins) {
                if (!seen_origins.insert(origin).second) continue;
                const PendingEntry src = pending_from_index(origin);
                add_spot(src.push_ea, src.length, src.mnemonic,
                         Reason::PushSurplus,
                         "surplus pending push for call @" + detail::format_ea_upper(site_ea),
                         src.op_class, src.form, "placeholder");
                emit_manual_marker(code, src.push_ea, src.mnemonic,
                                   Reason::PushSurplus);
                mark_primary(src.push_ea);
            }
        }
    }
}

// A direct call to an address inside this same function's decoded ranges is a
// local helper entry, not a separate function: MSVC emits lock/unlock
// wrappers, EH cleanup epilogues and similar out-of-line fragments inside the
// owning function's body, and `.lst` never gives them their own function.
// They are absent from the group index by construction, not by omission.
//
// Inline-expand the locally decoded CFG at the call site: each `ret` becomes
// a branch to an end label (the call's return continuation), and internal
// jumps keep targeting labels inside the expansion. Every instruction is
// re-lowered by the normal path, so frame slots (`frame_buf` / promoted
// locals), guest registers, x87 stack slots, flags and the pending argument
// stack are exactly those of the owning function. Only direct intra-region
// control flow that is stack-neutral at every block boundary (empty pending
// at entry and after each segment) is accepted; anything else stays
// fail-closed as unknown_target.
bool Lowerer::try_inline_intra_function_call(std::size_t call_index,
                                             guest_ea target,
                                             std::string& code) {
    if (in_.index == nullptr) return false;
    if (resolve_target(target).kind != TargetKind::Unknown) return false;
    const auto target_it = index_by_ea_.find(target);
    if (target_it == index_by_ea_.end()) return false;
    bool inside_own_ranges = false;
    for (const Interval& interval : intervals_) {
        if (interval.begin <= target && target < interval.end) {
            inside_own_ranges = true;
            break;
        }
    }
    if (!inside_own_ranges) return false;
    if (!pending_.empty()) return false;
    if (inline_active_.size() >= 8) return false;
    if (std::find(inline_active_.begin(), inline_active_.end(), target) !=
        inline_active_.end()) {
        return false;
    }

    const auto fallthrough_index = [&](std::size_t i) -> std::size_t {
        if (i + 1 >= insns_.size()) return kNpos;
        if (insns_[i].ea + insns_[i].length != insns_[i + 1].ea) return kNpos;
        return i + 1;
    };
    const auto target_index = [&](const DecodedInsn& insn) -> std::size_t {
        if (insn.branch != BranchKind::Direct || !insn.branch_target) {
            return kNpos;
        }
        const auto it = index_by_ea_.find(*insn.branch_target);
        return it == index_by_ea_.end() ? kNpos : it->second;
    };

    // ---- collect the local subroutine's decoded CFG ----
    std::vector<std::size_t> region;
    std::vector<bool> in_region(insns_.size(), false);
    std::vector<std::size_t> work;
    in_region[target_it->second] = true;
    work.push_back(target_it->second);
    bool ok = true;
    const auto add_successor = [&](std::size_t j) {
        if (j == kNpos || j >= insns_.size()) {
            ok = false;
            return;
        }
        if (!in_region[j]) {
            in_region[j] = true;
            work.push_back(j);
        }
    };
    while (!work.empty() && ok) {
        const std::size_t i = work.back();
        work.pop_back();
        region.push_back(i);
        const DecodedInsn& insn = insns_[i];
        if (states_[i].manual_pre) {
            ok = false;
            break;
        }
        // The static x87 stack height is planned per original block from the
        // function entry, so an inline copy at a call site with another depth
        // would use the wrong fp slots. Keep x87 subroutines fail-closed.
        if (find_x87_desc(insn.mnemonic) != nullptr) {
            ok = false;
            break;
        }
        switch (insn.op) {
            case Op::Ret:
                if (insn.operand_count != 0) ok = false;
                break;
            case Op::Jmp:
                add_successor(target_index(insn));
                break;
            case Op::Jcc:
                add_successor(target_index(insn));
                add_successor(fallthrough_index(i));
                break;
            case Op::Call:
                if (insn.branch != BranchKind::Direct) {
                    ok = false;
                    break;
                }
                if (call_st0_input(i) != 0 ||
                    effective_return_kind(call_return_kind(i)) ==
                        abi::ReturnKind::Double) {
                    ok = false;
                    break;
                }
                add_successor(fallthrough_index(i));
                break;
            case Op::Int3:
                ok = false;
                break;
            default:
                if (insn.flow == FlowClass::Trap ||
                    insn.flow == FlowClass::Unsupported) {
                    ok = false;
                    break;
                }
                add_successor(fallthrough_index(i));
                break;
        }
    }
    if (!ok || region.empty()) return false;
    std::sort(region.begin(), region.end());

    // Every flag consumer inside the expansion must have been planned from a
    // producer inside it. Cross-block / merge plans need flag phi variables
    // assigned on edges that this inlined copy does not emit, so they stay
    // fail-closed.
    for (const std::size_t i : region) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op != Op::Jcc && insn.op != Op::Setcc &&
            insn.op != Op::Sbb && insn.op != Op::Adc) {
            continue;
        }
        const ConsumerPlan& plan = consumer_plans_[i];
        if (!plan.analyzed || !plan.ok) return false;
        for (int b = 0; b < 5; ++b) {
            if ((plan.required & static_cast<u8>(1u << b)) == 0) continue;
            if (!plan.phi_expr[b].empty()) return false;
            const std::size_t src = plan.src[b];
            if (src == kNpos || src >= in_region.size() || !in_region[src]) {
                return false;
            }
        }
        if (!plan.merge_sources.empty()) return false;
    }

    // One expansion segment per original basic block. A label sits outside
    // each `{ ... }` scope so temporaries declared in one block never cross a
    // `goto` (the same scoping shape as emit_body's blocks).
    std::vector<std::vector<std::size_t>> segments;
    for (const std::size_t i : region) {
        if (segments.empty() ||
            insn_block_[segments.back().back()] != insn_block_[i]) {
            segments.push_back({});
        }
        segments.back().push_back(i);
    }
    for (const auto& segment : segments) {
        for (std::size_t k = 1; k < segment.size(); ++k) {
            if (segment[k] != segment[k - 1] + 1) return false;
        }
    }
    const auto next_region_index = [&](std::size_t i) -> std::size_t {
        auto it = std::lower_bound(region.begin(), region.end(), i);
        if (it == region.end() || *it != i) return kNpos;
        ++it;
        return it == region.end() ? kNpos : *it;
    };

    // Emission is transactional: a nested gate may still refuse after the
    // static scan (pending stack args, unresolved import contract). Restore
    // the full pre-attempt state and fall back to the normal manual path.
    const EmitResult saved_result = result_;
    const std::vector<InsnState> saved_states = states_;
    const std::vector<PendingEntry> saved_pending = pending_;
    const std::vector<FlagInfo> saved_producer_infos = producer_infos_;
    const std::size_t saved_temp = temp_counter_;
    const int saved_x87_depth = cur_x87_depth_;
    const bool saved_note_fallthrough = note_fallthrough_;

    const std::string label_prefix =
        "L_inl_" + detail::format_ea_bare(static_cast<u32>(insns_[call_index].ea)) + "_" +
        detail::format_ea_bare(static_cast<u32>(target));
    const auto label_of = [&](std::size_t i) {
        return label_prefix + "_" + detail::format_ea_bare(static_cast<u32>(insns_[i].ea));
    };
    const std::string end_label = label_prefix + "_end";

    std::string inline_code;
    inline_code += kIndent + "// local thunk @" + detail::format_ea_upper(target) +
                   " (same-function helper)\n";
    inline_active_.push_back(target);
    bool emitted_ok = true;
    for (const auto& segment : segments) {
        if (!pending_.empty()) {
            emitted_ok = false;
            break;
        }
        inline_code += kIndent + label_of(segment.front()) + ": {\n";
        for (std::size_t pos = 0; pos < segment.size() && emitted_ok; ++pos) {
            const std::size_t i = segment[pos];
            const DecodedInsn& insn = insns_[i];
            if (i < x87_depth_before_.size()) {
                cur_x87_depth_ = x87_depth_before_[i];
            }
            bool falls_through = true;
            if (states_[i].structural) {
                // Mirror emit_body's treatment of structural instructions
                // (frame prologue/epilogue, save pairs, stack updates,
                // no-ops): they emit no ordinary instruction code.
                if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    if (!(plain_add_esp_cleanup_delta(insn, &words) &&
                          try_pop_pending_words(pending_, words))) {
                        emitted_ok = false;
                        break;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    materialize_reserve_slots(i, inline_code);
                }
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    materialize_esp_slots(esp_it->second);
                }
                if (states_[i].save_pop) {
                    const u8 reg = states_[i].save_pop_reg;
                    if (is_value_gpr_index(reg) && !is_abi_param_reg(reg)) {
                        inline_code += kIndent + std::string(detail::value_gpr32_name(reg)) +
                                       " = 0;\n";
                    }
                }
            } else if (insn.op == Op::Ret) {
                if (!pending_.empty()) {
                    emitted_ok = false;
                    break;
                }
                inline_code += kIndent + "goto " + end_label + ";\n";
                falls_through = false;
            } else if (insn.op == Op::Jmp) {
                const std::size_t t = target_index(insn);
                if (t == kNpos || !in_region[t]) {
                    emitted_ok = false;
                    break;
                }
                inline_code += kIndent + "goto " + label_of(t) + ";\n";
                falls_through = false;
            } else if (insn.op == Op::Jcc) {
                std::string condition;
                if (!condition_from_plan(i, &condition)) {
                    emitted_ok = false;
                    break;
                }
                const std::size_t t = target_index(insn);
                const std::size_t fall = fallthrough_index(i);
                if (t == kNpos || !in_region[t] || fall == kNpos ||
                    !in_region[fall]) {
                    emitted_ok = false;
                    break;
                }
                inline_code += kIndent + "if (" +
                               strip_outer_parens(condition) + ") {\n";
                inline_code += kIndent + kIndent + "goto " + label_of(t) +
                               ";\n";
                inline_code += kIndent + "}\n";
                inline_code += kIndent + "goto " + label_of(fall) + ";\n";
                falls_through = false;
            } else if (insn.op == Op::Call) {
                const std::size_t spots_before = result_.spots.size();
                if (emit_direct_call(i, inline_code)) {
                    // Structured EH abort inside the inlined local helper: the
                    // abort is part of the expansion (not a reason to roll it
                    // back). It is noreturn, so the rest of this block is
                    // unreachable; stop lowering this segment.
                    break;
                }
                if (result_.spots.size() != spots_before) {
                    emitted_ok = false;
                    break;
                }
            } else {
                Reason fail_reason = Reason::OpUnsupported;
                std::string fail_detail;
                if (!lower_instruction(i, inline_code, &fail_reason,
                                       &fail_detail)) {
                    emitted_ok = false;
                    break;
                }
            }
            if (!falls_through) continue;
            const std::size_t fall = fallthrough_index(i);
            if (fall == kNpos || !in_region[fall]) {
                emitted_ok = false;
                break;
            }
            if (next_region_index(i) != fall) {
                inline_code += kIndent + "goto " + label_of(fall) + ";\n";
            }
        }
        if (!emitted_ok) break;
        inline_code += kIndent + "}\n";
    }
    inline_active_.pop_back();
    if (emitted_ok && !pending_.empty()) emitted_ok = false;
    if (!emitted_ok) {
        result_ = saved_result;
        states_ = saved_states;
        pending_ = saved_pending;
        producer_infos_ = saved_producer_infos;
        temp_counter_ = saved_temp;
        cur_x87_depth_ = saved_x87_depth;
        note_fallthrough_ = saved_note_fallthrough;
        return false;
    }
    inline_code += kIndent + end_label + ": ;\n";
    code += inline_code;
    return true;
}

bool Lowerer::emit_direct_call(std::size_t index, std::string& code) {
    const DecodedInsn& insn = insns_[index];
    const guest_ea target_ea = insn.branch_target ? *insn.branch_target : 0;
    if (target_ea == kAllocaProbe16Ea) {
        Operand eax_op{};
        eax_op.kind = OperandKind::Reg;
        eax_op.reg = Reg{RegClass::Gpr32, 0};
        eax_op.width_bits = 32;
        const ReadResult eax_val = read_operand(eax_op, insn, false);
        code += kIndent + "dyn_esp = frame_scope.alloca_16(" +
                (eax_val.ok ? eax_val.expr : std::string("rt::eax()")) +
                ");\n";
        return false;
    }
    if (target_ea != 0 &&
        try_inline_intra_function_call(index, target_ea, code)) {
        return false;
    }
    if (const EmitEhTarget* eh = eh_target_for_site(index)) {
        if (eh->target == EhTarget::AbortTrigger) {
            emit_eh_unimplemented(code, eh->ea, eh->symbol);
            pending_.clear();
            return true;
        }
        if (eh->target == EhTarget::Forbidden) {
            record_eh_forbidden(index, *eh, "direct_call");
            pending_.clear();
            return true;
        }
    }
    const CallGate gate = evaluate_call_gate(
        index, target_ea, pending_.size(), pending_entry_all_32(pending_),
        non_save_pending_count(pending_));
    if (gate.kind == CallGate::Kind::LiveImport) {
        const EmitImportContract* contract =
            find_import_contract(gate.target.slot_ea);
        if (contract != nullptr && !contract->shim_name.empty()) {
            bool ready = true;
            for (const PendingEntry& entry : pending_) {
                if (entry.value.empty() || entry.width_bits != 32) {
                    ready = false;
                    break;
                }
            }
            const bool varargs = contract->is_cdecl_varargs;
            const bool written = target_abs_slot_written(contract->slot_ea);
            bool arity_ok = false;
            std::string detail;
            if (written) {
                detail = "absolute slot written in function";
            } else if (!ready) {
                detail = "pending snapshot not materialized or width != 32";
            } else if (varargs) {
                arity_ok = pending_.size() >= contract->stack_slots &&
                           pending_.size() <= 255;
                if (!arity_ok) {
                    detail = "pending stack args " +
                             std::to_string(pending_.size()) +
                             " < contract fixed stack slots " +
                             std::to_string(contract->stack_slots);
                }
            } else {
                arity_ok = contract->state == ImportContractState::Usable &&
                           pending_.size() == contract->stack_slots;
                if (!arity_ok) {
                    detail = "pending stack args " +
                             std::to_string(pending_.size()) +
                             " != contract stack slots " +
                             std::to_string(contract->stack_slots);
                    if (contract->state != ImportContractState::Usable) {
                        detail += "; contract=" +
                                  std::string(import_contract_state_name(
                                      contract->state));
                    }
                }
            }
            if (!written && ready && arity_ok) {
                std::string args;
                for (std::size_t k = pending_.size(); k-- > 0;) {
                    if (!args.empty()) args += ", ";
                    args += pending_entry_value_expr(pending_[k]);
                }
                code += kIndent + "eax = rt::shim_" + contract->shim_name +
                        "(" + args + ");\n";
                ImportUse use;
                use.slot_ea = contract->slot_ea;
                use.arity = varargs ? contract->stack_slots
                                    : static_cast<u8>(pending_.size());
                use.shim_name = contract->shim_name;
                use.is_cdecl_varargs = varargs;
                result_.imports.push_back(use);
                pending_.clear();
                return false;
            }
            const Reason reason = Reason::CalleeAbiUnsupported;
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target_ea;
            record.tail = false;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = reason;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, reason, detail, code, false);
            return false;
        }
        bool ready = true;
        for (const PendingEntry& entry : pending_) {
            if (entry.value.empty()) ready = false;
        }
        if (ready && pending_.size() <= 255) {
            const u8 arity = static_cast<u8>(pending_.size());
            std::string args;
            for (std::size_t k = pending_.size(); k-- > 0;) {
                if (!args.empty()) args += ", ";
                args += pending_entry_value_expr(pending_[k]);
            }
            code += kIndent + "eax = rt::shim_" +
                    detail::format_ea_bare(static_cast<u32>(gate.target.slot_ea)) + "(" + args +
                    ");\n";
            ImportUse use;
            use.slot_ea = gate.target.slot_ea;
            use.arity = arity;
            result_.imports.push_back(use);
            pending_.clear();
            return false;
        }
        const Reason reason = ready ? Reason::CalleeAbiUnsupported
                                    : Reason::CalleeAbiUnsupported;
        const std::string detail =
            ready ? "import call arity exceeds 255"
                  : "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target_ea;
        record.tail = false;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = reason;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, reason, detail, code, false);
        return false;
    }
    if (gate.kind == CallGate::Kind::LiveTyped && gate.target.abi != nullptr) {
        std::string va_setup;
        const std::vector<std::string> args =
            live_typed_arguments(*gate.target.abi, &va_setup);
        const u8 st0_in = resolution_st0_inputs(*gate.target.abi);
        bool ready = true;
        for (const std::string& arg : args) {
            if (arg.empty()) ready = false;
        }
        if (ready && st0_in != 0 &&
            cur_x87_depth_ < static_cast<int>(st0_in)) {
            const std::string detail =
                cur_x87_depth_ < 0
                    ? "x87 stack height not statically determined for st0 "
                      "argument"
                    : "x87 stack height out of range for st0 argument";
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target_ea;
            record.tail = false;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::FpOrVector;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::FpOrVector, detail, code, false);
            return false;
        }
        if (ready) {
            std::string arg_text;
            for (const std::string& arg : args) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += arg;
            }
            for (u8 j = 0; j < st0_in; ++j) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += "fp" +
                            std::to_string(cur_x87_depth_ - st0_in + j);
            }
            const std::string callee = "guest_fn_" +
                    detail::format_ea_bare(static_cast<u32>(gate.target.target_ea));
            const abi::ReturnKind kind =
                effective_return_kind(gate.target.abi->return_kind);
            if (!va_setup.empty()) code += va_setup;
            if (is_divmod64_helper(gate.target.target_ea)) {
                if (args.size() != 4 || st0_in != 0) {
                    const std::string detail =
                        "divmod64 helper call requires 4 stack args and 0 x87 "
                        "inputs";
                    IncompatibleCall record;
                    record.site_ea = insn.ea;
                    record.target_ea = target_ea;
                    record.tail = false;
                    record.mnemonic = insn.mnemonic;
                    record.form = instruction_form(insn);
                    record.reason = Reason::CalleeAbiUnsupported;
                    record.detail = detail;
                    result_.incompatible.push_back(record);
                    handle_manual_call(index, Reason::CalleeAbiUnsupported,
                                       detail, code, false);
                    return false;
                }
                const std::string temp = new_temp();
                const char* helper = gate.target.target_ea == kAlldvrmEa
                                         ? "rt::sdivmod64"
                                         : "rt::udivmod64";
                code += kIndent + "const rt::divmod64_result " + temp + " = " +
                        helper + "(" + arg_text + ");\n";
                code += kIndent + "eax = " + temp + ".q_lo;\n";
                code += kIndent + "edx = " + temp + ".q_hi;\n";
                code += kIndent + "ecx = " + temp + ".r_lo;\n";
                code += kIndent + "ebx = " + temp + ".r_hi;\n";
            } else if (kind == abi::ReturnKind::U64) {
                const std::string temp = new_temp();
                code += kIndent + "const std::uint64_t " + temp + " = " +
                        callee + "(" + arg_text + ");\n";
                code += kIndent + "eax = static_cast<std::uint32_t>(" + temp +
                        ");\n";
                code += kIndent + "edx = static_cast<std::uint32_t>(" + temp +
                        " >> 32);\n";
            } else if (kind == abi::ReturnKind::Void) {
                code += kIndent + callee + "(" + arg_text + ");\n";
            } else if (kind == abi::ReturnKind::Double) {
                if (cur_x87_depth_ < 0 ||
                    cur_x87_depth_ < static_cast<int>(st0_in) ||
                    cur_x87_depth_ - static_cast<int>(st0_in) >= 8) {
                    const std::string detail =
                        cur_x87_depth_ < 0
                            ? "x87 stack height not statically determined "
                              "for Double return call"
                            : "x87 stack height out of range for Double "
                              "return call";
                    IncompatibleCall record;
                    record.site_ea = insn.ea;
                    record.target_ea = target_ea;
                    record.tail = false;
                    record.mnemonic = insn.mnemonic;
                    record.form = instruction_form(insn);
                    record.reason = Reason::FpOrVector;
                    record.detail = detail;
                    result_.incompatible.push_back(record);
                    handle_manual_call(index, Reason::FpOrVector, detail, code,
                                       false);
                    return false;
                }
                const int result_slot =
                    cur_x87_depth_ - static_cast<int>(st0_in);
                code += kIndent + "fp" + std::to_string(result_slot) +
                        " = " + callee + "(" + arg_text + ");\n";
            } else if (gate.target.target_ea == kSecurityCheckCookieEa) {
                code += kIndent + "(void)" + callee + "(" + arg_text + ");\n";
            } else {
                code +=
                    kIndent + "eax = " + callee + "(" + arg_text + ");\n";
            }
            {
                DirectCallStackEvidence ev;
                ev.call_ea = insn.ea;
                ev.target_ea = target_ea;
                ev.pending_slots = pending_.size();
                ev.all32 = pending_entry_all_32(pending_);
                ev.pending_lost =
                    index < pending_lost_at_.size() && pending_lost_at_[index];
                ev.live_typed = (gate.kind == CallGate::Kind::LiveTyped);
                const std::size_t b = block_of_insn(index);
                if (b != kNpos && b < blocks_.size()) {
                    for (std::size_t k = index + 1; k < blocks_[b].end; ++k) {
                        std::size_t add_words = 0;
                        if (plain_add_esp_cleanup_delta(insns_[k],
                                                        &add_words) &&
                            add_words > 0) {
                            ev.has_post_add_esp = true;
                            break;
                        }
                        if (insns_[k].op == Op::Call ||
                            insns_[k].op == Op::Push ||
                            insns_[k].op == Op::Pop ||
                            insns_[k].op == Op::Leave ||
                            is_sub_add_esp_imm(insns_[k]) ||
                            (insns_[k].gpr_write_mask & gpr_bit(4)) != 0) {
                            break;
                        }
                    }
                }
                result_.direct_call_evidence.push_back(ev);
            }
            const DirectPendingEffect effect =
                direct_pending_effect(index, gate, pending_.size());
            if (effect == DirectPendingEffect::PopSlots) {
                if (!try_pop_pending_words(pending_, gate.slots)) {
                    pending_.clear();
                }
            } else if (effect == DirectPendingEffect::ClearAll) {
                const std::size_t arg_window =
                    non_save_pending_count(pending_);
                if (gate.kind == CallGate::Kind::LiveTyped &&
                    gate.slots > arg_window) {
                    pending_.clear();
                } else {
                    pop_non_save_pending(pending_);
                }
            }
            return false;
        }
        const Reason reason = Reason::CalleeAbiUnsupported;
        const std::string detail =
            "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target_ea;
        record.tail = false;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = reason;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, reason, detail, code, false);
        return false;
    }
    record_gate_diagnostics(gate.target, insn.ea, insn.length,
                            insn.mnemonic, code);
    IncompatibleCall record;
    record.site_ea = insn.ea;
    record.target_ea = target_ea;
    record.tail = false;
    record.mnemonic = insn.mnemonic;
    record.form = instruction_form(insn);
    record.reason = gate.reason;
    record.detail = gate.detail;
    result_.incompatible.push_back(record);
    handle_manual_call(index, gate.reason, gate.detail, code, false);
    return false;
}

void Lowerer::emit_indirect_call(std::size_t index, std::string& code) {
    const DecodedInsn& insn = insns_[index];
    IndirectPlan plan = index < indirect_plans_.size()
                            ? indirect_plans_[index]
                            : IndirectPlan{};
    if (!plan.live) {
        const Reason reason =
            plan.valid ? plan.reason : Reason::IndirectSignatureAmbiguous;
        const std::string detail =
            plan.valid ? plan.detail : "indirect call analysis missing";
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    const std::size_t n = pending_.size();
    bool snapshot_ok = plan.stack_args <= n;
    if (snapshot_ok) {
        for (std::size_t k = 0; k < plan.stack_args; ++k) {
            if (pending_[n - 1 - k].value.empty()) {
                snapshot_ok = false;
                break;
            }
        }
    }
    if (!snapshot_ok) {
        std::string detail = "pending snapshot not materialized";
        if (!plan.has_abs_target && plan.has_target_slot) {
            detail = "target_slot=" + detail::format_ea_upper(plan.target_slot) + "; " + detail;
        }
        if (plan.has_override) {
            // Overrides fail closed: record the error (driver exits 2); no
            // silent degradation.
            plan.live = false;
            plan.status = IndirectStatus::ManualUnsupported;
            plan.reason = Reason::IndirectSignatureUnsupported;
            plan.detail = detail;
            plan.note = plan.note.empty() ? detail : plan.note + "; " + detail;
            if (index < indirect_plans_.size()) {
                indirect_plans_[index] = plan;
            }
            result_.override_errors.push_back(
                "override @" + detail::format_ea_upper(insn.ea) +
                ": pending snapshot not materialized");
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan.target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan.reason;
            rec.detail = detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            handle_manual_call(index, plan.reason, detail, code, false);
            return;
        }
        // Auto plan (target priority or fallback): downgrade to manual and
        // keep plan/record/manual/incompatible consistent. Pending accounting
        // is unchanged: the auto plan consumed all pending and the manual
        // call clears them as well.
        const bool target_abi_used =
            plan.abi_source == TargetAbiSource::GroupAbi ||
            plan.abi_source == TargetAbiSource::ImportContract;
        const Reason reason = target_abi_used
                                  ? Reason::IndirectTargetArgsMismatch
                                  : Reason::IndirectSignatureUnsupported;
        plan.live = false;
        plan.status = IndirectStatus::ManualUnsupported;
        plan.reason = reason;
        plan.detail = detail;
        plan.note = detail;
        if (index < indirect_plans_.size()) {
            indirect_plans_[index] = plan;
        }
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan.target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = reason;
        rec.detail = detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    // Win32 shim manifest: a statically resolved import whose contract
    // carries a shim_name is called directly as rt::shim_<name>(...). The
    // typed rt::resolve_fn<Fn>(target)(...) path remains for contracts without
    // a shim name (S2c compatibility) and for every other target class.
    if (plan.target_resolution == TargetResolution::Import &&
        plan.target_abi_usable &&
        plan.abi_source == TargetAbiSource::ImportContract) {
        const EmitImportContract* contract =
            find_import_contract(plan.resolved_ea);
        if (contract != nullptr && !contract->shim_name.empty() &&
            !target_abs_slot_written(contract->slot_ea)) {
            const bool varargs = contract->is_cdecl_varargs;
            const bool varargs_window =
                varargs && contract->state == ImportContractState::VarArgs;
            const std::size_t arg_window =
                varargs_window ? non_save_pending_count(pending_) : n;
            // R1: a stdcall shim consumes only the top plan.stack_args pushes;
            // lower pending pushes are pre-positioned outer-call arguments and
            // remain for a later call in the same block.
            const bool arity_ok =
                varargs
                    ? (arg_window >= contract->stack_slots &&
                       arg_window <= 255)
                    : (contract->state == ImportContractState::Usable &&
                       n >= plan.stack_args &&
                       plan.stack_args == contract->stack_slots);
            if (arity_ok) {
                const std::size_t take =
                    varargs ? arg_window : plan.stack_args;
                std::string args;
                for (std::size_t k = 0; k < take; ++k) {
                    if (!args.empty()) args += ", ";
                    args += pending_entry_value_expr(pending_[n - 1 - k]);
                }
                code += kIndent + "eax = rt::shim_" + contract->shim_name +
                        "(" + args + ");\n";
                ImportUse use;
                use.slot_ea = contract->slot_ea;
                use.arity = varargs ? contract->stack_slots
                                    : static_cast<u8>(take);
                use.shim_name = contract->shim_name;
                use.is_cdecl_varargs = varargs;
                result_.imports.push_back(use);
                if (!(varargs_window && n > arg_window)) {
                    for (std::size_t k = 0; k < take; ++k) pending_.pop_back();
                }
                return;
            }
        }
    }
    std::vector<std::string> param_decls;
    std::vector<std::string> arg_exprs;
    const auto add_reg = [&](bool present, const char* name) {
        if (!present) return;
        param_decls.push_back(std::string("std::uint32_t /*") + name + "*/");
        arg_exprs.push_back(name);
    };
    add_reg(plan.ecx, "ecx");
    add_reg(plan.edx, "edx");
    add_reg(plan.eax, "eax");
    add_reg(plan.ebx, "ebx");
    add_reg(plan.esi, "esi");
    add_reg(plan.edi, "edi");
    for (std::size_t k = 0; k < plan.stack_args; ++k) {
        const std::string value = pending_entry_value_expr(pending_[n - 1 - k]);
        param_decls.push_back("std::uint32_t /*arg" + std::to_string(k) + "*/");
        arg_exprs.push_back(value);
    }
    const abi::ReturnKind kind =
        effective_return_kind(plan.return_kind);
    const char* return_type = "std::uint32_t";
    switch (kind) {
        case abi::ReturnKind::U64: return_type = "std::uint64_t"; break;
        case abi::ReturnKind::Double: return_type = "double"; break;
        case abi::ReturnKind::Void: return_type = "void"; break;
        case abi::ReturnKind::U32:
        case abi::ReturnKind::Unknown:
        default: return_type = "std::uint32_t"; break;
    }
    std::string fn_type = std::string(return_type) + "(";
    for (std::size_t i = 0; i < param_decls.size(); ++i) {
        if (i != 0) fn_type += ", ";
        fn_type += param_decls[i];
    }
    fn_type += ")";
    std::uint8_t reg_mask = 0u;
    if (plan.ecx) reg_mask |= (1u << 0);
    if (plan.edx) reg_mask |= (1u << 1);
    if (plan.eax) reg_mask |= (1u << 2);
    if (plan.ebx) reg_mask |= (1u << 3);
    if (plan.esi) reg_mask |= (1u << 4);
    if (plan.edi) reg_mask |= (1u << 5);
    char reg_mask_buf[8];
    std::snprintf(reg_mask_buf, sizeof(reg_mask_buf), "0x%02Xu",
                  static_cast<unsigned>(reg_mask));
    std::string call =
        "rt::resolve_fn<" + fn_type + ", " + reg_mask_buf + ">(" +
        plan.target_expr + ")(";
    for (std::size_t i = 0; i < arg_exprs.size(); ++i) {
        if (i != 0) call += ", ";
        call += arg_exprs[i];
    }
    call += ")";
    if (kind == abi::ReturnKind::U64) {
        const std::string temp = new_temp();
        code += kIndent + "const std::uint64_t " + temp + " = " + call +
                ";\n";
        code += kIndent + "eax = static_cast<std::uint32_t>(" + temp + ");\n";
        code += kIndent + "edx = static_cast<std::uint32_t>(" + temp +
                " >> 32);\n";
    } else if (kind == abi::ReturnKind::Void) {
        code += kIndent + call + ";\n";
    } else if (kind == abi::ReturnKind::Double) {
        if (cur_x87_depth_ < 0 || cur_x87_depth_ >= 8) {
            const std::string detail =
                cur_x87_depth_ < 0
                    ? "x87 stack height not statically determined for "
                      "Double return call"
                    : "x87 stack height out of range for Double return call";
            plan.live = false;
            plan.status = IndirectStatus::ManualUnsupported;
            plan.reason = Reason::FpOrVector;
            plan.detail = detail;
            plan.note = detail;
            if (index < indirect_plans_.size()) {
                indirect_plans_[index] = plan;
            }
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan.target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = Reason::FpOrVector;
            rec.detail = detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            handle_manual_call(index, Reason::FpOrVector, detail, code, false);
            return;
        }
        code += kIndent + "fp" + std::to_string(cur_x87_depth_) + " = " +
                call + ";\n";
    } else {
        code += kIndent + "eax = " + call + ";\n";
    }
    {
        const EmitImportContract* contract =
            plan.target_resolution == TargetResolution::Import
                ? find_import_contract(plan.resolved_ea)
                : nullptr;
        const bool varargs_keep_all =
            !plan.has_override &&
            plan.abi_source == TargetAbiSource::ImportContract &&
            contract != nullptr && contract->is_cdecl_varargs &&
            contract->state == ImportContractState::VarArgs &&
            pending_.size() > non_save_pending_count(pending_);
        if (!varargs_keep_all) {
            for (std::size_t k = 0; k < plan.stack_args; ++k) {
                pending_.pop_back();
            }
        }
    }
}

void Lowerer::emit_tail_call(std::size_t index, const TargetInfo& target,
                             std::string& code) {
    const DecodedInsn& insn = insns_[index];
    const CallGate gate = evaluate_call_gate(
        index, target.target_ea, pending_.size(),
        pending_entry_all_32(pending_));
    const abi::ReturnKind caller_kind =
        effective_return_kind(caller_return_kind());
    if (gate.kind == CallGate::Kind::LiveImport) {
        if (caller_kind != abi::ReturnKind::U32) {
            const std::string detail =
                "tail call return kind mismatch: caller=" +
                std::string(abi::return_kind_name(caller_kind)) +
                " callee=u32";
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target.target_ea;
            record.tail = true;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::CalleeAbiUnsupported;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::CalleeAbiUnsupported, detail,
                               code, true);
            return;
        }
        bool ready = true;
        for (const PendingEntry& entry : pending_) {
            if (entry.value.empty()) ready = false;
        }
        if (ready && pending_.size() <= 255) {
            const u8 arity = static_cast<u8>(pending_.size());
            std::string args;
            for (std::size_t k = pending_.size(); k-- > 0;) {
                if (!args.empty()) args += ", ";
                args += pending_entry_value_expr(pending_[k]);
            }
            code += kIndent + "return rt::shim_" +
                    detail::format_ea_bare(static_cast<u32>(gate.target.slot_ea)) + "(" + args +
                    ");\n";
            ImportUse use;
            use.slot_ea = gate.target.slot_ea;
            use.arity = arity;
            result_.imports.push_back(use);
            pending_.clear();
            return;
        }
        const std::string detail =
            ready ? "import tail call arity exceeds 255"
                  : "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target.target_ea;
        record.tail = true;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = Reason::CalleeAbiUnsupported;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, Reason::CalleeAbiUnsupported, detail, code,
                           true);
        return;
    }
    // Entry-stack forwarding for a direct tail `jmp` only: the caller's own
    // declared stack parameters are exactly the missing callee slots, ESP is
    // provably back at its entry value at this jmp, and the cleanup/ret-imm
    // contract matches the target. Normal calls never take this branch.
    bool entry_fill = false;
    if (gate.kind == CallGate::Kind::Gated &&
        gate.reason == Reason::CallArgsMismatch && gate.missing_stack_only &&
        gate.target.abi != nullptr) {
        const abi::BodyAbiResolution& target_abi = *gate.target.abi;
        if (insn.op == Op::Jmp && pending_.empty() && have_abi_ &&
            abi_ != nullptr && call_gate_reliable(*abi_) &&
            call_gate_reliable(target_abi) &&
            !(in_.facts != nullptr &&
              in_.facts->frame != abi::BodyFrameKind::Frameless &&
              in_.facts->has_esp_memory_access) &&
            abi_->varargs_min_fixed_slots == 0 &&
            target_abi.varargs_min_fixed_slots == 0 &&
            abi_->cleanup == target_abi.cleanup &&
            abi_->ret_imm_bytes == target_abi.ret_imm_bytes &&
            abi_->ret_imm_unique == target_abi.ret_imm_unique &&
            index < esp_delta_known_.size() && esp_delta_known_[index] &&
            esp_delta_before_[index] == 0 &&
            index < pending_lost_at_.size() && !pending_lost_at_[index]) {
            const std::size_t wanted = gate.slots - pending_.size();
            std::vector<abi::BodyStackArg> params = abi_->stack_params;
            if (params.empty()) {
                for (const u32 offset : abi_->stack_offsets) {
                    abi::BodyStackArg param;
                    param.stack_off = offset;
                    param.ebp_disp = 8u + offset;
                    param.width_bits = 32;
                    params.push_back(param);
                }
            }
            std::sort(params.begin(), params.end(),
                      [](const abi::BodyStackArg& a,
                         const abi::BodyStackArg& b) {
                          return a.stack_off < b.stack_off;
                      });
            bool ok = wanted > 0 && wanted <= 255u &&
                      params.size() == wanted;
            for (std::size_t k = 0; ok && k < params.size(); ++k) {
                const abi::BodyStackArg& arg = params[k];
                bool slot_address_taken = arg.address_taken;
                if (slot_address_taken && abi_->inherited) {
                    slot_address_taken = true;
                    if (in_.facts != nullptr) {
                        bool own_taken = false;
                        for (const abi::BodyStackArg& own :
                             in_.facts->stack_args) {
                            if (own.stack_off == arg.stack_off &&
                                own.address_taken) {
                                own_taken = true;
                                break;
                            }
                        }
                        slot_address_taken = own_taken;
                    }
                }
                if (arg.stack_off != static_cast<u32>(k) * 4u ||
                    slot_address_taken || arg.width_unconfirmed) {
                    ok = false;
                }
                if (arg.width_bits != 0 && arg.width_bits != 8 &&
                    arg.width_bits != 16 && arg.width_bits != 32) {
                    ok = false;
                }
            }
            std::vector<abi::BodyStackArg> target_params =
                target_abi.stack_params;
            if (target_params.empty()) {
                for (u32 k = 0; k < gate.slots; ++k) {
                    abi::BodyStackArg param;
                    param.stack_off = k * 4u;
                    param.width_bits = 32;
                    target_params.push_back(param);
                }
            }
            ok = ok && target_params.size() == gate.slots;
            for (std::size_t k = 0; ok && k < target_params.size(); ++k) {
                const abi::BodyStackArg& arg = target_params[k];
                if (arg.stack_off != static_cast<u32>(k) * 4u ||
                    arg.width_unconfirmed ||
                    (arg.width_bits != 0 && arg.width_bits != 8 &&
                     arg.width_bits != 16 && arg.width_bits != 32)) {
                    ok = false;
                }
            }
            // Register inputs required by the callee must come from the
            // caller's own signature or from a full 32-bit definition in the
            // caller body before this jmp. Otherwise forwarding the generated
            // local would silently pass its zero initialization.
            if (ok) {
                const u8 defined = index < gpr_def_before_.size()
                                       ? gpr_def_before_[index]
                                       : 0;
                const auto reg_ok = [&](bool target_needs,
                                        bool caller_declares,
                                        u8 gpr_index) {
                    if (!target_needs) return true;
                    if (caller_declares) return true;
                    return (defined & gpr_bit(gpr_index)) != 0;
                };
                ok = reg_ok(target_abi.eax, abi_->eax, 0) &&
                     reg_ok(target_abi.ecx, abi_->ecx, 1) &&
                     reg_ok(target_abi.edx, abi_->edx, 2) &&
                     reg_ok(target_abi.ebx, abi_->ebx, 3) &&
                     reg_ok(target_abi.esi, abi_->esi, 6) &&
                     reg_ok(target_abi.edi, abi_->edi, 7);
            }
            entry_fill = ok;
        }
    }
    if ((gate.kind == CallGate::Kind::LiveTyped || entry_fill) &&
        gate.target.abi != nullptr) {
        const abi::ReturnKind callee_kind =
            effective_return_kind(gate.target.abi->return_kind);
        if (caller_kind != callee_kind) {
            const std::string detail =
                "tail call return kind mismatch: caller=" +
                std::string(abi::return_kind_name(caller_kind)) +
                " callee=" +
                std::string(abi::return_kind_name(callee_kind));
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target.target_ea;
            record.tail = true;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::CalleeAbiUnsupported;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::CalleeAbiUnsupported, detail,
                               code, true);
            return;
        }
        const u8 st0_in = resolution_st0_inputs(*gate.target.abi);
        std::vector<std::string> args;
        std::string va_setup;
        if (entry_fill) {
            const abi::BodyAbiResolution& callee = *gate.target.abi;
            if (callee.ecx) args.push_back("ecx");
            if (callee.edx) args.push_back("edx");
            if (callee.eax) args.push_back("eax");
            if (callee.ebx) args.push_back("ebx");
            if (callee.esi) args.push_back("esi");
            if (callee.edi) args.push_back("edi");
            for (u32 k = 0; k < gate.slots; ++k) {
                args.push_back("arg" + std::to_string(k));
            }
        } else {
            args = live_typed_arguments(*gate.target.abi, &va_setup);
        }
        bool ready = true;
        for (const std::string& arg : args) {
            if (arg.empty()) ready = false;
        }
        if (ready && st0_in != 0 &&
            cur_x87_depth_ < static_cast<int>(st0_in)) {
            const std::string detail =
                cur_x87_depth_ < 0
                    ? "x87 stack height not statically determined for st0 "
                      "tail call argument"
                    : "x87 stack height out of range for st0 tail call "
                      "argument";
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target.target_ea;
            record.tail = true;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::FpOrVector;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::FpOrVector, detail, code, true);
            return;
        }
        if (ready) {
            std::string arg_text;
            for (const std::string& arg : args) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += arg;
            }
            for (u8 j = 0; j < st0_in; ++j) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += "fp" +
                            std::to_string(cur_x87_depth_ - st0_in + j);
            }
            if (!va_setup.empty()) code += va_setup;
            if (is_divmod64_helper(gate.target.target_ea)) {
                const std::string detail =
                    "tail jump to divmod64 helper is unsupported (4-register "
                    "output ABI)";
                IncompatibleCall record;
                record.site_ea = insn.ea;
                record.target_ea = target.target_ea;
                record.tail = true;
                record.mnemonic = insn.mnemonic;
                record.form = instruction_form(insn);
                record.reason = Reason::CalleeAbiUnsupported;
                record.detail = detail;
                result_.incompatible.push_back(record);
                handle_manual_call(index, Reason::CalleeAbiUnsupported, detail,
                                   code, true);
                pending_.clear();
                return;
            }
            if (gate.target.target_ea == kSecurityCheckCookieEa) {
                code += kIndent + "(void)guest_fn_" +
                        detail::format_ea_bare(static_cast<u32>(gate.target.target_ea)) + "(" +
                        arg_text + ");\n";
                code += kIndent + "return eax;\n";
            } else {
                code += kIndent + "return guest_fn_" +
                        detail::format_ea_bare(static_cast<u32>(gate.target.target_ea)) + "(" +
                        arg_text + ");\n";
            }
            pending_.clear();
            return;
        }
        const std::string detail =
            "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target.target_ea;
        record.tail = true;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = Reason::CalleeAbiUnsupported;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, Reason::CalleeAbiUnsupported, detail, code,
                           true);
        return;
    }
    record_gate_diagnostics(gate.target, insn.ea, insn.length,
                            insn.mnemonic, code);
    IncompatibleCall record;
    record.site_ea = insn.ea;
    record.target_ea = target.target_ea;
    record.tail = true;
    record.mnemonic = insn.mnemonic;
    record.form = instruction_form(insn);
    record.reason = gate.reason;
    record.detail = gate.detail;
    result_.incompatible.push_back(record);
    handle_manual_call(index, gate.reason, gate.detail, code, true);
}

void Lowerer::handle_manual_call(std::size_t index, Reason reason,
                                 const std::string& detail,
                                 std::string& code, bool tail) {
    const DecodedInsn& insn = insns_[index];
    std::string full_detail = detail;
    if (!pending_.empty()) {
        std::vector<std::size_t> origins;
        for (const PendingEntry& entry : pending_) {
            origins.insert(origins.end(), entry.origins.begin(),
                           entry.origins.end());
        }
        std::sort(origins.begin(), origins.end());
        origins.erase(std::unique(origins.begin(), origins.end()),
                      origins.end());
        full_detail += " pending_push=";
        bool first = true;
        for (const std::size_t origin : origins) {
            if (!first) full_detail += ",";
            first = false;
            full_detail += detail::format_ea_upper(insns_[origin].ea);
        }
        for (const std::size_t origin : origins) {
            const PendingEntry src = pending_from_index(origin);
            add_spot(src.push_ea, src.length, src.mnemonic,
                     Reason::CallArgsUnconsumed,
                     "consumed by manual call @" + detail::format_ea_upper(insn.ea) + " " +
                         insn.mnemonic,
                     src.op_class, src.form, "manual_call_args");
            emit_manual_marker(code, src.push_ea, src.mnemonic,
                               Reason::CallArgsUnconsumed);
            mark_primary(src.push_ea);
        }
        pending_.clear();
    }
    emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
    add_spot(insn.ea, insn.length, insn.mnemonic, reason, full_detail,
             instruction_class(insn), instruction_form(insn), "call_skipped");
    emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
    if (tail) {
        emit_return_value(code, true);
    } else {
        code += kIndent + "eax = 0x00000000u; // " +
                comment_safe("placeholder for MANUAL @" + detail::format_ea_upper(insn.ea)) +
                "\n";
    }
    states_[index].primary_manual = true;
}

void Lowerer::handle_manual_instruction(std::size_t index, Reason reason,
                                        const std::string& detail,
                                        std::string& code) {
    const DecodedInsn& insn = insns_[index];
    if (insn.op == Op::Call) {
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
    add_spot(insn.ea, insn.length, insn.mnemonic, reason, detail,
             instruction_class(insn), instruction_form(insn), "placeholder");
    emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
    for (const u8 g : kValueGprs) {
        if ((insn.gpr_write_mask & gpr_bit(g)) == 0) continue;
        code += kIndent + std::string(detail::value_gpr32_name(g)) +
                " = 0x00000000u; // " +
                comment_safe("placeholder for MANUAL @" + detail::format_ea_upper(insn.ea)) +
                "\n";
    }
    if (insn.op == Op::Push) {
        emit_push_snapshot(index, "0x00000000u", code);
        pending_.push_back(pending_from_index(index));
    } else if (insn.op == Op::Pop) {
        // P1.9: a manual non-call Pop does not silently consume pending.
    }
    states_[index].primary_manual = true;
}

void Lowerer::handle_control(std::size_t block_index, std::size_t index,
                             std::string& code) {
    const DecodedInsn& insn = insns_[index];
    if (insn.op == Op::Int3) {
        // int3 is a noreturn guest breakpoint trap. The runtime helper aborts
        // loudly; the placeholder return keeps the non-runtime stub well
        // formed on the unreachable path.
        code += kIndent + "rt::trap(" + detail::format_u32_literal(0xCCu) + ");\n";
        emit_return_value(code, true);
        return;
    }
    if (insn.op == Op::Ret) {
        if (states_[index].manual_pre) {
            handle_manual_instruction(index, states_[index].pre_reason,
                                      states_[index].pre_detail, code);
        }
        emit_return_value(code);
        return;
    }
    if (insn.op == Op::Jmp) {
        if (index < switch_plans_.size() && switch_plans_[index].valid) {
            const SwitchJumpPlan& plan = switch_plans_[index];
            code += kIndent + "switch (static_cast<std::uint32_t>(" +
                    detail::value_gpr32_name(plan.index_reg) + ")) {\n";
            struct CaseGroup {
                guest_ea target_ea = 0;
                std::vector<u32> labels;
            };
            std::vector<CaseGroup> groups;
            for (const SwitchCaseFact& row : plan.cases) {
                auto group = std::find_if(
                    groups.begin(), groups.end(),
                    [&](const CaseGroup& g) {
                        return g.target_ea == row.target_ea;
                    });
                if (group == groups.end()) {
                    groups.push_back(CaseGroup{row.target_ea, {}});
                    group = groups.end() - 1;
                }
                group->labels.push_back(row.index);
            }
            const std::string body_indent = kIndent + "    ";
            for (const CaseGroup& group : groups) {
                for (const u32 label : group.labels) {
                    code += kIndent + "case " + detail::format_u32_literal(label) + ":\n";
                }
                const std::size_t target_block =
                    block_for_start(group.target_ea);
                if (target_block == kNpos) {
                    // Defensive: analyze_switch_jumps proved every target is
                    // a decoded instruction start, hence a block leader.
                    code += body_indent +
                            "rt::manual_trap(" + detail::format_u32_literal(in_.entry_ea) +
                            ", " + detail::format_u32_literal(insn.ea) +
                            ", \"jmp\", \"indirect_jump\");\n";
                    continue;
                }
                emit_pending_merge_edge(block_index, target_block, code,
                                        body_indent);
                emit_flag_phi_edge(block_index, target_block, code,
                                   body_indent);
                code += body_indent + "goto " +
                        label_for(blocks_[target_block].start) + ";\n";
            }
            code += kIndent + "default:\n";
            code += body_indent + "rt::manual_trap(" +
                    detail::format_u32_literal(in_.entry_ea) + ", " + detail::format_u32_literal(insn.ea) +
                    ", \"jmp\", \"indirect_jump\");\n";
            code += kIndent + "}\n";
            return;
        }
        if (insn.branch != BranchKind::Direct || !insn.branch_target) {
            const Reason reason = Reason::IndirectJump;
            std::string detail = "indirect jump not lowered";
            const IndirectTailJumpPlan plan =
                index < tail_jump_plans_.size() ? tail_jump_plans_[index]
                                                : IndirectTailJumpPlan{};
            if (plan.recognized || !plan.detail.empty()) {
                detail = plan.detail.empty()
                             ? "indirect tail jmp lowering failed"
                             : plan.detail;
                if (plan.recognized && plan.live) {
                    bool ready = true;
                    std::string fail_detail;
                    std::vector<std::string> stack_exprs;
                    if (plan.consumes_pending) {
                        const std::size_t n = pending_.size();
                        if (n != plan.stack_args) {
                            ready = false;
                            fail_detail =
                                "pending stack args " +
                                std::to_string(n) +
                                " != tail jmp stack args " +
                                std::to_string(plan.stack_args);
                        } else {
                            for (std::size_t k = 0; k < plan.stack_args; ++k) {
                                const PendingEntry& entry =
                                    pending_[n - 1 - k];
                                if (entry.width_bits != 32) {
                                    ready = false;
                                    fail_detail =
                                        "pending push @" +
                                        detail::format_ea_upper(entry.push_ea) + " width " +
                                        std::to_string(entry.width_bits) +
                                        " != 32";
                                    break;
                                }
                                if (entry.value.empty()) {
                                    ready = false;
                                    fail_detail =
                                        "pending snapshot not materialized";
                                    break;
                                }
                                stack_exprs.push_back(
                                    pending_entry_value_expr(entry));
                            }
                        }
                    } else if (plan.uses_entry_stack) {
                        const bool stack_neutral_prefix =
                            index < esp_delta_known_.size() &&
                            esp_delta_known_[index] &&
                            esp_delta_before_[index] == 0 &&
                            index < unverified_sp_before_.size() &&
                            !unverified_sp_before_[index];
                        if (!stack_neutral_prefix || !pending_.empty()) {
                            ready = false;
                            fail_detail =
                                "entry stack args no longer eligible";
                        } else {
                            std::string stack_detail;
                            if (!entry_iat_stack_args_ok(plan.stack_args,
                                                         &stack_detail)) {
                                ready = false;
                                fail_detail = stack_detail;
                            } else {
                                for (std::size_t k = 0; k < plan.stack_args;
                                     ++k) {
                                    stack_exprs.push_back(
                                        "arg" + std::to_string(k));
                                }
                            }
                        }
                    } else if (!pending_.empty()) {
                        ready = false;
                        fail_detail = "unexpected pending stack args";
                    }
                    const abi::ReturnKind caller_kind =
                        effective_return_kind(caller_return_kind());
                    const abi::ReturnKind fn_kind =
                        effective_return_kind(plan.return_kind);
                    if (ready && caller_kind != fn_kind) {
                        ready = false;
                        fail_detail =
                            "tail call return kind mismatch: caller=" +
                            std::string(abi::return_kind_name(caller_kind)) +
                            " callee=" +
                            std::string(abi::return_kind_name(fn_kind));
                    }
                    if (ready) {
                        const bool import_target =
                            plan.target_resolution ==
                            TargetResolution::Import;
                        // The direct shim call is only valid for the static
                        // import-contract signature; an explicit site override
                        // goes through resolve_fn<Fn> so its signature is
                        // checked at runtime.
                        if (import_target && !plan.has_override) {
                            const EmitImportContract* contract =
                                find_import_contract(plan.resolved_ea);
                            if (contract != nullptr &&
                                !contract->shim_name.empty() &&
                                !contract->is_cdecl_varargs &&
                                contract->state ==
                                    ImportContractState::Usable &&
                                !target_abs_slot_written(
                                    contract->slot_ea)) {
                                std::string arg_text;
                                for (const std::string& arg : stack_exprs) {
                                    if (!arg_text.empty()) arg_text += ", ";
                                    arg_text += arg;
                                }
                                code += kIndent + "return rt::shim_" +
                                        contract->shim_name + "(" + arg_text +
                                        ");\n";
                                ImportUse use;
                                use.slot_ea = contract->slot_ea;
                                use.arity = plan.stack_args;
                                use.shim_name = contract->shim_name;
                                result_.imports.push_back(use);
                                if (plan.consumes_pending) pending_.clear();
                                return;
                            }
                        }
                        const char* return_type = "std::uint32_t";
                        switch (fn_kind) {
                            case abi::ReturnKind::U64:
                                return_type = "std::uint64_t";
                                break;
                            case abi::ReturnKind::Double:
                                return_type = "double";
                                break;
                            case abi::ReturnKind::Void:
                                return_type = "void";
                                break;
                            case abi::ReturnKind::U32:
                            case abi::ReturnKind::Unknown:
                            default:
                                return_type = "std::uint32_t";
                                break;
                        }
                        std::string fn_type = std::string(return_type) + "(";
                        bool first_param = true;
                        const auto add_param =
                            [&](bool present, const char* name) {
                                if (!present) return;
                                if (!first_param) fn_type += ", ";
                                first_param = false;
                                fn_type += std::string("std::uint32_t /*") +
                                           name + "*/";
                            };
                        add_param(plan.ecx, "ecx");
                        add_param(plan.edx, "edx");
                        add_param(plan.eax, "eax");
                        add_param(plan.ebx, "ebx");
                        add_param(plan.esi, "esi");
                        add_param(plan.edi, "edi");
                        for (std::size_t k = 0; k < plan.stack_args; ++k) {
                            if (!first_param) fn_type += ", ";
                            first_param = false;
                            fn_type +=
                                "std::uint32_t /*arg" +
                                std::to_string(k) + "*/";
                        }
                        fn_type += ")";
                        std::vector<std::string> arg_exprs;
                        if (plan.ecx) arg_exprs.push_back("ecx");
                        if (plan.edx) arg_exprs.push_back("edx");
                        if (plan.eax) arg_exprs.push_back("eax");
                        if (plan.ebx) arg_exprs.push_back("ebx");
                        if (plan.esi) arg_exprs.push_back("esi");
                        if (plan.edi) arg_exprs.push_back("edi");
                        for (const std::string& expr : stack_exprs) {
                            arg_exprs.push_back(expr);
                        }
                        std::string target_expr = plan.target_expr;
                        if (import_target && plan.resolved_ea != 0) {
                            // The import slot is the single source of the
                            // runtime handle (a reg target may hold the
                            // import-thunk EA, which resolve_fn cannot
                            // dispatch).
                            target_expr = "rt::rd32(" +
                                          detail::format_u32_literal(static_cast<u32>(
                                              plan.resolved_ea)) +
                                          ")";
                        }
                        std::uint8_t reg_mask = 0u;
                        if (plan.ecx) reg_mask |= (1u << 0);
                        if (plan.edx) reg_mask |= (1u << 1);
                        if (plan.eax) reg_mask |= (1u << 2);
                        if (plan.ebx) reg_mask |= (1u << 3);
                        if (plan.esi) reg_mask |= (1u << 4);
                        if (plan.edi) reg_mask |= (1u << 5);
                        char reg_mask_buf[8];
                        std::snprintf(reg_mask_buf, sizeof(reg_mask_buf),
                                      "0x%02Xu",
                                      static_cast<unsigned>(reg_mask));
                        std::string call =
                            "rt::resolve_fn<" + fn_type + ", " + reg_mask_buf +
                            ">(" + target_expr + ")(";
                        for (std::size_t k = 0; k < arg_exprs.size(); ++k) {
                            if (k != 0) call += ", ";
                            call += arg_exprs[k];
                        }
                        call += ")";
                        if (fn_kind == abi::ReturnKind::Void) {
                            code += kIndent + call + ";\n";
                            // A void tail jump must not fall through into the
                            // next block emitted in address order.
                            code += kIndent + "return;\n";
                        } else {
                            code += kIndent + "return " + call + ";\n";
                        }
                        if (plan.consumes_pending) pending_.clear();
                        return;
                    }
                    detail = fail_detail;
                }
            }
            emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
            add_spot(insn.ea, insn.length, insn.mnemonic, reason,
                     detail,
                     instruction_class(insn), instruction_form(insn),
                     "placeholder");
            states_[index].primary_manual = true;
            emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
            emit_return_value(code);
            return;
        }
        const std::size_t target = block_for_start(*insn.branch_target);
        if (target != kNpos) {
            emit_pending_merge_edge(block_index, target, code, kIndent);
            emit_flag_phi_edge(block_index, target, code, kIndent);
            code += kIndent + "goto " + label_for(blocks_[target].start) +
                    ";\n";
            return;
        }
        if (const EmitEhTarget* eh = eh_target_for_site(index)) {
            if (eh->target == EhTarget::AbortTrigger) {
                emit_eh_unimplemented(code, eh->ea, eh->symbol);
                pending_.clear();
                return;
            }
            if (eh->target == EhTarget::Forbidden) {
                record_eh_forbidden(index, *eh, "tail_jmp");
                pending_.clear();
                return;
            }
        }
        if (is_cxx_frame_handler3_funclet_tail(index)) {
            code += kIndent + "rt::manual_trap(" + detail::format_u32_literal(in_.entry_ea) +
                    ", " + detail::format_u32_literal(insn.ea) + ", \"jmp\", "
                    "\"seh_cxx_frame_handler3\");\n";
            emit_return_value(code);
            return;
        }
        const TargetInfo info = resolve_target(*insn.branch_target);
        emit_tail_call(index, info, code);
        return;
    }
    if (insn.op != Op::Jcc) return;

    const std::size_t fallthrough = fallthrough_block(block_index);
    const bool target_valid =
        insn.branch == BranchKind::Direct && insn.branch_target.has_value() &&
        block_for_start(*insn.branch_target) != kNpos;
    const auto emit_fallthrough = [&]() {
        if (fallthrough == kNpos) {
            emit_return_value(code);
            note_fallthrough_ = true;
            return;
        }
        emit_pending_merge_edge(block_index, fallthrough, code, kIndent);
        emit_flag_phi_edge(block_index, fallthrough, code, kIndent);
        code += kIndent + "goto " + label_for(blocks_[fallthrough].start) +
                ";\n";
    };

    if (insn.branch != BranchKind::Direct) {
        const Reason reason = Reason::IndirectJump;
        emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
        add_spot(insn.ea, insn.length, insn.mnemonic, reason,
                 "indirect conditional jump not lowered",
                 instruction_class(insn), instruction_form(insn),
                 "manual_branch_not_taken");
        states_[index].primary_manual = true;
        emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
        code += kIndent + "if (false) {}\n";
        emit_fallthrough();
        return;
    }

    Reason reason = Reason::UnknownTarget;
    std::string detail;
    std::string condition;
    bool ok = false;
    if (!target_valid) {
        reason = Reason::UnknownTarget;
        detail = insn.branch_target
                     ? "conditional target " + detail::format_ea_upper(*insn.branch_target) +
                           " is not a decoded block"
                     : std::string("conditional branch has no target");
    } else {
        const ConsumerPlan& plan = consumer_plans_[index];
        if (!plan.analyzed) {
            reason = Reason::FlagPrevNoProduce;
            detail = "flag source not planned";
        } else if (!plan.ok) {
            reason = plan.reason;
            detail = plan.detail;
        } else {
            std::string cf;
            std::string zf;
            std::string sf;
            std::string of;
            std::string pf;
            bool ready = true;
            const auto take = [&](int b, u8 bit, std::string* out) {
                if (!plan.phi_expr[b].empty()) {
                    *out = plan.phi_expr[b];
                    return;
                }
                const std::size_t src = plan.src[b];
                if (src == kNpos) {
                    ready = false;
                    return;
                }
                const std::string expr =
                    bit_expr_from_info(producer_infos_[src], bit);
                if (expr.empty()) {
                    ready = false;
                    return;
                }
                *out = expr;
            };
            if ((plan.required & kFlagCf) != 0) take(0, kFlagCf, &cf);
            if ((plan.required & kFlagZf) != 0) take(1, kFlagZf, &zf);
            if ((plan.required & kFlagSf) != 0) take(2, kFlagSf, &sf);
            if ((plan.required & kFlagOf) != 0) take(3, kFlagOf, &of);
            if ((plan.required & kFlagPf) != 0) take(4, kFlagPf, &pf);
            if (ready) {
                condition = cond_from_bits(insn.cond, cf, zf, sf, of, pf);
                if (!condition.empty()) ok = true;
            }
            if (!ok) {
                reason = Reason::FlagPrevNoProduce;
                detail = "condition could not be formed from planned sources";
            }
        }
    }
    if (!ok) {
        emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
        add_spot(insn.ea, insn.length, insn.mnemonic, reason, detail,
                 instruction_class(insn), instruction_form(insn),
                 "manual_branch_not_taken");
        states_[index].primary_manual = true;
        emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
        code += kIndent + "if (false) {}\n";
        emit_fallthrough();
        return;
    }
    const std::size_t target = block_for_start(*insn.branch_target);
    code += kIndent + "if (" + strip_outer_parens(condition) + ") {\n";
    emit_pending_merge_edge(block_index, target, code, kIndent + kIndent);
    emit_flag_phi_edge(block_index, target, code, kIndent + kIndent);
    code += kIndent + kIndent + "goto " +
            label_for(blocks_[target].start) + ";\n";
    code += kIndent + "}\n";
    emit_fallthrough();
}

bool Lowerer::lower_instruction(std::size_t index, std::string& out,
                                Reason* fail_reason, std::string* fail_detail) {
    const DecodedInsn& insn = insns_[index];
    const ProducerPlan& plan = producer_plans_[index];
    std::string code;
    const std::size_t saved_counter = temp_counter_;
    const std::size_t saved_pending = pending_.size();
    const auto fail = [&](Reason reason, const std::string& detail) {
        *fail_reason = reason;
        *fail_detail = detail;
        temp_counter_ = saved_counter;
        if (pending_.size() > saved_pending) pending_.resize(saved_pending);
        return false;
    };
    if (insn.flow == FlowClass::Unsupported) {
        return fail(Reason::UnsupportedControlFlow,
                    "unsupported control flow at " + detail::format_ea_upper(insn.ea));
    }
    if ((insn.op == Op::Call || insn.op == Op::Jmp) &&
        insn.branch == BranchKind::Direct && insn.branch_target &&
        (*insn.branch_target == kAllocaProbeEa ||
         *insn.branch_target == kAllocaProbe8Ea)) {
        return fail(Reason::FrameModified,
                    "dynamic frame allocation call at " + detail::format_ea_upper(insn.ea));
    }
    const auto assign_temp = [&](const std::string& name,
                                 const std::string& expr) {
        if (name.empty()) return;
        if (plan.cross) {
            code += kIndent + name + " = " + expr + ";\n";
        } else {
            code += kIndent + "std::uint32_t " + name + " = " + expr + ";\n";
        }
    };
    const auto store_info = [&](FlagKind kind, u8 width, u32 count,
                                const std::string& lhs,
                                const std::string& rhs,
                                const std::string& result,
                                const std::string& cf_in) {
        FlagInfo info;
        info.kind = kind;
        info.width = width;
        info.count = count;
        info.lhs = lhs;
        info.rhs = rhs;
        info.result = result;
        info.cf_in = cf_in;
        producer_infos_[index] = info;
    };
    if (is_seh_handler_stub_establisher_frame_load(index)) {
        out += kIndent +
               "edx = 0u; /* seh handler stub establisher frame */\n";
        return true;
    }
    if (const MmxDesc* mmx = find_mmx_desc(insn.mnemonic);
        mmx != nullptr && is_mmx_instruction(insn)) {
        Reason mmx_reason = Reason::FormUnsupported;
        std::string mmx_detail;
        if (!lower_mmx(index, insn, mmx->kind, code, &mmx_reason,
                       &mmx_detail)) {
            return fail(mmx_reason, mmx_detail);
        }
        out += code;
        return true;
    }
    if (const X87Desc* x87 = find_x87_desc(insn.mnemonic)) {
        const X87Action action = classify_x87(insn, *x87);
        if (!action.ok) return fail(action.reason, action.detail);
        Reason x87_reason = Reason::FpOrVector;
        std::string x87_detail;
        if (!lower_x87(index, action, code, &x87_reason, &x87_detail)) {
            return fail(x87_reason, x87_detail);
        }
        out += code;
        return true;
    }
    if (is_supported_atomic_form(insn)) {
        const std::string& mnemonic = insn.mnemonic;
        if (mnemonic.rfind("xchg", 0) == 0) {
            const Operand& first = insn.operands[0];
            const Operand& second = insn.operands[1];
            if (first.kind == OperandKind::Reg &&
                second.kind == OperandKind::Reg) {
                ReadResult a = read_operand(first, insn, false);
                if (!a.ok) return fail(a.reason, a.detail);
                ReadResult b = read_operand(second, insn, false);
                if (!b.ok) return fail(b.reason, b.detail);
                const std::string tmp = new_temp();
                code += kIndent + "std::uint32_t " + tmp + " = " +
                        mask_expr(a.expr, 32) + ";\n";
                if (!assign_gpr(first.reg, mask_expr(b.expr, 32), code,
                                fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
                if (!assign_gpr(second.reg, tmp, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                const Operand& mem = first.kind == OperandKind::Mem ? first
                                                                   : second;
                const Operand& reg = first.kind == OperandKind::Mem ? second
                                                                   : first;
                ReadResult value = read_operand(reg, insn, false);
                if (!value.ok) return fail(value.reason, value.detail);
                const std::string old = new_temp();
                code += kIndent + "std::uint32_t " + old +
                        " = rt::atomic_xchg32(" + read_address(mem.mem) +
                        ", " + mask_expr(value.expr, 32) + ");\n";
                if (!assign_gpr(reg.reg, old, code, fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
        } else if (mnemonic.rfind("xadd", 0) == 0) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string rhs_val = mask_expr(rhs.expr, 32);
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            const std::string call =
                "rt::atomic_xadd32(" + read_address(dst.mem) + ", " +
                rhs_val + ")";
            std::string old_expr;
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, call);
                old_expr = plan.lhs_temp;
            } else {
                old_expr = new_temp();
                code += kIndent + "std::uint32_t " + old_expr + " = " +
                        call + ";\n";
            }
            if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + old_expr + " + " + rhs_val + ")");
            }
            if (!assign_gpr(src.reg, old_expr, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            store_info(FlagKind::Add, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        } else if (mnemonic.rfind("cmpxchg", 0) == 0) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult desired = read_operand(src, insn, false);
            if (!desired.ok) return fail(desired.reason, desired.detail);
            const std::string desired_val = mask_expr(desired.expr, 32);
            if (plan.need_lhs) assign_temp(plan.lhs_temp, "eax");
            const std::string lhs_expr =
                plan.need_lhs ? plan.lhs_temp : std::string("eax");
            const std::string res = new_temp();
            code += kIndent + "rt::cmpxchg_result " + res +
                    " = rt::atomic_cmpxchg32(" + read_address(dst.mem) +
                    ", eax, " + desired_val + ");\n";
            std::string old_expr;
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, res + ".old_value");
                old_expr = plan.rhs_temp;
            } else {
                old_expr = new_temp();
                code += kIndent + "std::uint32_t " + old_expr + " = " + res +
                        ".old_value;\n";
            }
            if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + lhs_expr + " - " + old_expr + ")");
            }
            code += kIndent + "if (!" + res + ".exchanged) {\n" + kIndent +
                    kIndent + "eax = " + old_expr + ";\n" + kIndent + "}\n";
            store_info(FlagKind::Cmp, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        } else if (insn.lock &&
                   (insn.op == Op::Inc || insn.op == Op::Dec)) {
            const Operand& dst = insn.operands[0];
            const bool inc = insn.op == Op::Inc;
            const std::string call =
                std::string("rt::atomic_") + (inc ? "inc32(" : "dec32(") +
                read_address(dst.mem) + ")";
            const std::string delta =
                inc ? " + 0x00000001u" : " - 0x00000001u";
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, call);
                if (plan.need_result) {
                    assign_temp(plan.result_temp,
                                "(" + plan.lhs_temp + delta + ")");
                }
            } else if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + call + delta + ")");
            } else {
                code += kIndent + call + ";\n";
            }
            store_info(inc ? FlagKind::Inc : FlagKind::Dec, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        } else {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string rhs_val = mask_expr(rhs.expr, 32);
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            const char* helper = "add32";
            const char* op_text = " + ";
            FlagKind kind = FlagKind::Add;
            switch (insn.op) {
                case Op::Add:
                    helper = "add32";
                    op_text = " + ";
                    kind = FlagKind::Add;
                    break;
                case Op::Sub:
                    helper = "sub32";
                    op_text = " - ";
                    kind = FlagKind::Sub;
                    break;
                case Op::And:
                    helper = "and32";
                    op_text = " & ";
                    kind = FlagKind::And;
                    break;
                case Op::Or:
                    helper = "or32";
                    op_text = " | ";
                    kind = FlagKind::Or;
                    break;
                case Op::Xor:
                    helper = "xor32";
                    op_text = " ^ ";
                    kind = FlagKind::Xor;
                    break;
                default:
                    break;
            }
            const std::string call =
                std::string("rt::atomic_") + helper + "(" +
                read_address(dst.mem) + ", " + rhs_val + ")";
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, call);
                if (plan.need_result) {
                    assign_temp(plan.result_temp, "(" + plan.lhs_temp +
                                                      op_text + rhs_val +
                                                      ")");
                }
            } else if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + call + op_text + rhs_val + ")");
            } else {
                code += kIndent + call + ";\n";
            }
            store_info(kind, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        }
        out += code;
        return true;
    }
    StringOpPlan string_plan;
    if (classify_string_op(insn, &string_plan)) {
        if (!string_op_lowerable(insn, string_plan,
                                 function_contains_std(insns_))) {
            return fail(Reason::StringOp, "string instruction");
        }
        const std::string width_text = std::to_string(string_plan.width);
        const std::string step =
            detail::format_u32_literal(static_cast<u32>(string_plan.width / 8u));
        const bool rep = string_plan.rep == 0xF3;
        const auto emit_step = [&](const std::string& indent) {
            if (string_plan.kind == StringOpKind::Movs) {
                code += indent + "rt::wr" + width_text + "(edi, rt::rd" +
                        width_text + "(esi));\n";
                code += indent + "esi = (esi + " + step + ");\n";
                code += indent + "edi = (edi + " + step + ");\n";
            } else {
                code += indent + "rt::wr" + width_text + "(edi, " +
                        mask_expr("eax", string_plan.width) + ");\n";
                code += indent + "edi = (edi + " + step + ");\n";
            }
        };
        if (rep) {
            code += kIndent + "while (ecx != 0x00000000u) {\n";
            emit_step(kIndent + kIndent);
            code += kIndent + kIndent + "ecx = (ecx - 0x00000001u);\n";
            code += kIndent + "}\n";
        } else {
            emit_step(kIndent);
        }
        out += code;
        return true;
    }
    if (is_pause_hint(insn)) {
        out += kIndent + "// pause (spin-wait hint)\n";
        return true;
    }
    if (is_cpuid_insn(insn)) {
        const std::string res = new_temp();
        code += kIndent + "rt::cpuid_result " + res + " = rt::cpuid(eax);\n";
        code += kIndent + "eax = " + res + ".eax;\n";
        code += kIndent + "ebx = " + res + ".ebx;\n";
        code += kIndent + "ecx = " + res + ".ecx;\n";
        code += kIndent + "edx = " + res + ".edx;\n";
        out += code;
        return true;
    }
    switch (insn.op) {
        case Op::Mov: {
            if (const auto dyn_it = dyn_esp_read_insns_.find(index);
                dyn_it != dyn_esp_read_insns_.end()) {
                const std::int64_t delta = dyn_it->second;
                const std::string expr =
                    (delta == 0)
                        ? std::string("dyn_esp")
                        : (delta > 0
                               ? "(dyn_esp + " +
                                     detail::format_u32_literal(static_cast<u32>(delta)) + ")"
                               : "(dyn_esp - " +
                                     detail::format_u32_literal(static_cast<u32>(-delta)) + ")");
                const Operand& dst = insn.operands[0];
                if (dst.kind == OperandKind::Reg) {
                    if (!assign_gpr(dst.reg, expr, code, fail_reason,
                                    fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                } else {
                    if (!write_memory(dst, expr, insn, code, fail_reason,
                                      fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                }
                break;
            }
            if (insn.operand_count == 2 &&
                insn.operands[1].kind == OperandKind::Reg &&
                insn.operands[1].reg.cls == RegClass::Gpr32 &&
                insn.operands[1].reg.index == 4 &&
                !pending_.empty() &&
                pending_.back().is_addr_slot &&
                !pending_.back().value.empty()) {
                const Operand& dst = insn.operands[0];
                if (dst.kind == OperandKind::Reg &&
                    dst.reg.cls == RegClass::Gpr32 &&
                    dst.reg.index != 4) {
                    if (!assign_gpr(dst.reg, pending_.back().value,
                                    code, fail_reason, fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                    break;
                }
                if (dst.kind == OperandKind::Mem &&
                    dst.width_bits == 32 &&
                    insn.address_width_bits == 32 &&
                    dst.mem.address_width_bits == 32 &&
                    !insn.lock && insn.rep == 0 &&
                    insn.seg_override == SegOverride::None &&
                    dst.mem.has_base &&
                    dst.mem.base.cls == RegClass::Gpr32 &&
                    dst.mem.base.index == 5 &&
                    !dst.mem.has_index) {
                    const MemPlan dst_plan =
                        plan_memory(insn, dst, false);
                    if (dst_plan.ok &&
                        (dst_plan.kind == MemPlan::Kind::FrameLocal ||
                         dst_plan.kind == MemPlan::Kind::StackParam)) {
                        if (!write_memory(dst, pending_.back().value, insn,
                                          code, fail_reason, fail_detail)) {
                            temp_counter_ = saved_counter;
                            return false;
                        }
                        break;
                    }
                }
            }
            const auto slot_it = esp_slot_by_mov_.find(index);
            if (slot_it != esp_slot_by_mov_.end()) {
                const EspSlotAlloc& alloc = esp_slot_allocs_[slot_it->second];
                const std::string slot_expr =
                    "(rt::frame_base() + " +
                    detail::format_u32_literal(static_cast<u32>(0u - alloc.frame_neg_offset)) +
                    ")";
                if (!assign_gpr(insn.operands[0].reg, slot_expr, code,
                                fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
                break;
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string masked = mask_expr(value.expr, dst.width_bits);
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, masked, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, masked, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            break;
        }
        case Op::Movzx: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string masked =
                "(" + value.expr + " & " + detail::format_u32_literal(width_mask(src.width_bits)) +
                ")";
            if (!assign_gpr(dst.reg, masked, code, fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Not: {
            const Operand& dst = insn.operands[0];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            const std::string lhs_val = mask_expr(old.expr, width);
            const std::string expr = "(~" + lhs_val + ")";
            const std::string result_expr =
                width == 32 ? expr : "(" + expr + " & " + detail::format_u32_literal(mask) + ")";
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, result_expr, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, result_expr, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            break;
        }
        case Op::Movsx: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const u8 width = src.width_bits;
            const std::string masked = mask_expr(value.expr, width);
            std::string expr;
            if (width == 8) {
                expr =
                    "static_cast<std::uint32_t>(static_cast<std::int32_t>("
                    "static_cast<std::int8_t>(" +
                    masked + ")))";
            } else {
                expr =
                    "static_cast<std::uint32_t>(static_cast<std::int32_t>("
                    "static_cast<std::int16_t>(" +
                    masked + ")))";
            }
            if (!assign_gpr(dst.reg, expr, code, fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Lea: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const MemPlan plan = plan_memory(insn, src, true);
            if (!plan.ok) {
                *fail_reason = plan.reason;
                *fail_detail = plan.detail;
                return false;
            }
            std::string address;
            if (plan.kind == MemPlan::Kind::FrameIndexed) {
                if (!frame_buffer_mode_) {
                    *fail_reason = Reason::FrameSlotUnknown;
                    *fail_detail = "frame indexed LEA without frame buffer";
                    return false;
                }
                address =
                    "rt::addr32(&frame_buf[" +
                    frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                              plan.index_scale, 0) +
                    "])";
            } else if (plan.kind == MemPlan::Kind::FrameLocal) {
                if (frame_buffer_mode_) {
                    const auto off = frame_buffer_offset(
                        static_cast<std::int32_t>(plan.frame_offset), 0);
                    if (!off.has_value()) {
                        *fail_reason = Reason::FrameSlotUnknown;
                        *fail_detail = "frame buffer address out of range";
                        return false;
                    }
                    address =
                        "rt::addr32(&frame_buf[" + hex_compact(*off) + "])";
                } else {
                    u32 shift_bits = 0;
                    const PromotedLocalSlot* slot = find_promoted_local(
                        static_cast<std::int32_t>(plan.frame_offset), 8,
                        &shift_bits);
                    if (slot != nullptr) {
                        address = "rt::addr32(&" + slot->name + ")";
                        if (shift_bits != 0) {
                            address = "(" + address + " + " +
                                      detail::format_u32_literal(shift_bits / 8u) + ")";
                        }
                    } else {
                        address = "(rt::frame_base() + " +
                                  detail::format_u32_literal(plan.frame_offset) + ")";
                    }
                }
            } else if (plan.kind == MemPlan::Kind::StackParam) {
                const auto packed_it =
                    packed_args_active_
                        ? packed_args_slots_.find(plan.stack_off)
                        : packed_args_slots_.end();
                const auto arg_buf_it =
                    frame_buffer_mode_
                        ? fuzzy_sp_arg_buf_off_.find(plan.stack_off)
                        : fuzzy_sp_arg_buf_off_.end();
                if (packed_it != packed_args_slots_.end()) {
                    address = "rt::addr32(&packed_args[" +
                              hex_compact(packed_it->second.offset +
                                          plan.byte_offset) +
                              "])";
                } else if (arg_buf_it != fuzzy_sp_arg_buf_off_.end()) {
                    address = "rt::addr32(&frame_buf[" +
                              hex_compact(arg_buf_it->second.offset +
                                          plan.byte_offset) +
                              "])";
                } else {
                    const std::string name =
                        "arg" + std::to_string(plan.stack_off / 4u);
                    if (abi_ != nullptr &&
                        abi_->varargs_min_fixed_slots != 0 &&
                        (plan.stack_off / 4u) ==
                            abi_->varargs_min_fixed_slots) {
                        address = name;
                    } else {
                        address = "rt::addr32(&" + name + ")";
                    }
                    if (plan.byte_offset != 0) {
                        address = "(" + address + " + " +
                                  detail::format_u32_literal(plan.byte_offset) + ")";
                    }
                }
            } else {
                address = read_address(src.mem);
            }
            if (!assign_gpr(dst.reg, address, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Cdq: {
            code += kIndent +
                    "edx = (static_cast<std::int32_t>(eax) < 0) ? "
                    "0xffffffffu : 0x00000000u;\n";
            break;
        }
        case Op::Cmp:
        case Op::Test: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            ReadResult lhs = read_operand(dst, insn, false);
            if (!lhs.ok) return fail(lhs.reason, lhs.detail);
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string lhs_val = mask_expr(lhs.expr, width);
            std::string rhs_val = mask_expr(rhs.expr, width);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            std::string result;
            if (plan.need_result) {
                std::string expr =
                    insn.op == Op::Cmp
                        ? "(" + lhs_val + " - " + rhs_val + ")"
                        : "(" + lhs_val + " & " + rhs_val + ")";
                if (width != 32) {
                    expr = "(" + expr + " & " + detail::format_u32_literal(mask) + ")";
                }
                assign_temp(plan.result_temp, expr);
                result = plan.result_temp;
            }
            store_info(insn.op == Op::Cmp ? FlagKind::Cmp : FlagKind::Test,
                       width, 0, plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(), result,
                       std::string());
            break;
        }
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Sbb:
        case Op::Adc: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            std::string cf_in;
            if (insn.op == Op::Sbb || insn.op == Op::Adc) {
                const ConsumerPlan& cp = consumer_plans_[index];
                const std::string op_text =
                    insn.op == Op::Sbb ? "sbb" : "adc";
                if (!cp.analyzed) {
                    return fail(Reason::FlagPrevNoProduce,
                                op_text + " CF source was not planned");
                }
                if (!cp.ok) return fail(cp.reason, cp.detail);
                if (!cf_from_plan(index, &cf_in)) {
                    return fail(Reason::FlagPrevNoProduce,
                                op_text + " CF source expression unavailable");
                }
            }
            ReadResult lhs = read_operand(dst, insn, false);
            if (!lhs.ok) return fail(lhs.reason, lhs.detail);
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string lhs_val = mask_expr(lhs.expr, width);
            std::string rhs_val = mask_expr(rhs.expr, width);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            std::string expr;
            switch (insn.op) {
                case Op::Add: expr = "(" + lhs_val + " + " + rhs_val + ")"; break;
                case Op::Sub: expr = "(" + lhs_val + " - " + rhs_val + ")"; break;
                case Op::And: expr = "(" + lhs_val + " & " + rhs_val + ")"; break;
                case Op::Or: expr = "(" + lhs_val + " | " + rhs_val + ")"; break;
                case Op::Xor: expr = "(" + lhs_val + " ^ " + rhs_val + ")"; break;
                case Op::Sbb:
                    expr = "(" + lhs_val + " - " + rhs_val + " - (" + cf_in +
                           " ? 0x00000001u : 0x00000000u))";
                    break;
                case Op::Adc:
                    expr = "(" + lhs_val + " + " + rhs_val + " + (" + cf_in +
                           " ? 0x00000001u : 0x00000000u))";
                    break;
                default: break;
            }
            std::string result_expr =
                width == 32 ? expr : "(" + expr + " & " + detail::format_u32_literal(mask) + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, result_expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : result_expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            FlagKind kind = FlagKind::Add;
            if (insn.op == Op::Sub) kind = FlagKind::Sub;
            if (insn.op == Op::And) kind = FlagKind::And;
            if (insn.op == Op::Or) kind = FlagKind::Or;
            if (insn.op == Op::Xor) kind = FlagKind::Xor;
            if (insn.op == Op::Sbb) kind = FlagKind::Sbb;
            if (insn.op == Op::Adc) kind = FlagKind::Adc;
            store_info(kind, width, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(), result,
                       cf_in);
            break;
        }
        case Op::Inc:
        case Op::Dec:
        case Op::Neg: {
            const Operand& dst = insn.operands[0];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            std::string lhs_val = mask_expr(old.expr, width);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            std::string expr;
            if (insn.op == Op::Inc) {
                expr = "(" + lhs_val + " + 0x00000001u)";
            } else if (insn.op == Op::Dec) {
                expr = "(" + lhs_val + " - 0x00000001u)";
            } else {
                expr = "(0x00000000u - " + lhs_val + ")";
            }
            std::string result_expr =
                width == 32 ? expr : "(" + expr + " & " + detail::format_u32_literal(mask) + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, result_expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : result_expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            store_info(insn.op == Op::Inc
                           ? FlagKind::Inc
                           : (insn.op == Op::Dec ? FlagKind::Dec
                                                 : FlagKind::Neg),
                       width, 0, plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(), result, std::string());
            break;
        }
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const bool variable = src.kind == OperandKind::Reg;
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            u32 count = 0;
            if (!variable) {
                count = static_cast<u32>(src.imm) & 31u;
                if (count == 0) {
                    // Shift/rotate by zero leaves destination and flags
                    // untouched.
                    break;
                }
            }
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            // 8/16-bit sources can be uint8_t/uint16_t; convert to uint32_t
            // before shifting so the shift cannot overflow a promoted int.
            std::string lhs_val =
                width == 32 ? old.expr
                            : "static_cast<std::uint32_t>(" + old.expr + ")";
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            const std::string shift_expr =
                variable ? "(ecx & 0x0000001fu)" : detail::format_u32_literal(count);
            std::string expr;
            if (insn.op == Op::Shl) {
                expr = "static_cast<std::uint32_t>((" + lhs_val + ") << " +
                       shift_expr + ")";
            } else if (insn.op == Op::Shr) {
                expr = "static_cast<std::uint32_t>((" + lhs_val + ") >> " +
                       shift_expr + ")";
            } else if (insn.op == Op::Sar) {
                std::string signed_lhs = "static_cast<std::int32_t>(" +
                                         lhs_val + ")";
                if (width == 8) {
                    signed_lhs =
                        "static_cast<std::int32_t>(static_cast<std::int8_t>(" +
                        lhs_val + "))";
                } else if (width == 16) {
                    signed_lhs =
                        "static_cast<std::int32_t>(static_cast<std::int16_t>(" +
                        lhs_val + "))";
                }
                expr = "static_cast<std::uint32_t>(" + signed_lhs + " >> " +
                       shift_expr + ")";
            } else if (variable) {
                // std::rotl/std::rotr reduce the count modulo the operand
                // width and define count == 0 as the unchanged value without
                // UB.
                const char* rotate =
                    insn.op == Op::Ror ? "std::rotr" : "std::rotl";
                const char* uint_ty =
                    width == 8 ? "std::uint8_t"
                               : (width == 16 ? "std::uint16_t"
                                              : "std::uint32_t");
                expr =
                    "static_cast<std::uint32_t>(" + std::string(rotate) + "("
                    "static_cast<" + std::string(uint_ty) + ">(" +
                    lhs_val + "), static_cast<int>(" + shift_expr + ")))";
            } else {
                const u32 eff_count = count & (width - 1u);
                if (eff_count == 0) {
                    expr = lhs_val;
                } else if (insn.op == Op::Ror) {
                    expr = "static_cast<std::uint32_t>((" + lhs_val + " >> " +
                           detail::format_u32_literal(eff_count) + ") | (" + lhs_val + " << " +
                           detail::format_u32_literal(width - eff_count) + "))";
                } else {
                    expr = "static_cast<std::uint32_t>((" + lhs_val + " << " +
                           detail::format_u32_literal(eff_count) + ") | (" + lhs_val + " >> " +
                           detail::format_u32_literal(width - eff_count) + "))";
                }
            }
            if (width != 32) {
                expr = "(" + expr + " & " + detail::format_u32_literal(mask) + ")";
            }
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            // Variable shifts deliberately provide no static flag expressions
            // (flag_effect_for writes all bits with no defines). Static shifts
            // record the width-masked lhs/result so 8/16/32-bit consumers can
            // reference the defined bits.
            if (!variable &&
                (width == 32 || insn.op == Op::Shl || insn.op == Op::Shr ||
                 insn.op == Op::Sar)) {
                FlagKind kind = FlagKind::Shl;
                if (insn.op == Op::Shr) kind = FlagKind::Shr;
                if (insn.op == Op::Sar) kind = FlagKind::Sar;
                if (insn.op == Op::Rol) kind = FlagKind::Rol;
                if (insn.op == Op::Ror) kind = FlagKind::Ror;
                store_info(kind, width, count,
                           plan.need_lhs ? plan.lhs_temp : std::string(),
                           std::string(), result, std::string());
            }
            break;
        }
        case Op::Shld:
        case Op::Shrd: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const Operand& count_op = insn.operands[2];
            const bool variable = count_op.kind == OperandKind::Reg;
            u32 count = 0;
            if (!variable) {
                count = static_cast<u32>(count_op.imm) & 31u;
                if (count == 0) break;
            }
            ReadResult lhs = read_reg(dst.reg);
            if (!lhs.ok) return fail(lhs.reason, lhs.detail);
            ReadResult rhs = read_reg(src.reg);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string lhs_val = mask_expr(lhs.expr, 32);
            const std::string rhs_val = mask_expr(rhs.expr, 32);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            std::string expr;
            if (variable) {
                const std::string n = "(ecx & 0x0000001fu)";
                if (insn.op == Op::Shld) {
                    expr = "static_cast<std::uint32_t>((" + n +
                           " == 0x00000000u ? (" + lhs_val + ") : ((" +
                           lhs_val + " << " + n + ") | (" + rhs_val +
                           " >> (0x00000020u - " + n + ")))))";
                } else {
                    expr = "static_cast<std::uint32_t>((" + n +
                           " == 0x00000000u ? (" + lhs_val + ") : ((" +
                           lhs_val + " >> " + n + ") | (" + rhs_val +
                           " << (0x00000020u - " + n + ")))))";
                }
            } else if (insn.op == Op::Shld) {
                expr = "static_cast<std::uint32_t>((" + lhs_val + " << " +
                       detail::format_u32_literal(count) + ") | (" + rhs_val + " >> " +
                       detail::format_u32_literal(32u - count) + "))";
            } else {
                expr = "static_cast<std::uint32_t>((" + lhs_val + " >> " +
                       detail::format_u32_literal(count) + ") | (" + rhs_val + " << " +
                       detail::format_u32_literal(32u - count) + "))";
            }
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : expr;
            if (!assign_gpr(dst.reg, written, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            if (!variable) {
                store_info(insn.op == Op::Shld ? FlagKind::Shld
                                               : FlagKind::Shrd,
                           32, count,
                           plan.need_lhs ? plan.lhs_temp : std::string(),
                           std::string(), result, std::string());
            }
            break;
        }
        case Op::Rcr: {
            const Operand& dst = insn.operands[0];
            const Operand& count_op = insn.operands[1];
            const u32 count = static_cast<u32>(count_op.imm) & 31u;
            if (count == 0) break;
            const ConsumerPlan& cp = consumer_plans_[index];
            if (!cp.analyzed) {
                return fail(Reason::FlagPrevNoProduce,
                            "rcr CF source was not planned");
            }
            if (!cp.ok) return fail(cp.reason, cp.detail);
            std::string cf_in;
            if (!cf_from_plan(index, &cf_in)) {
                return fail(Reason::FlagPrevNoProduce,
                            "rcr CF source expression unavailable");
            }
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            std::string lhs_val = mask_expr(old.expr, 32);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            const std::string shifted = new_temp();
            code += kIndent + "std::uint64_t " + shifted +
                    " = (static_cast<std::uint64_t>(" + cf_in +
                    " ? 0x00000001u : 0x00000000u) << 0x00000020u) | "
                    "static_cast<std::uint64_t>(" +
                    lhs_val + ");\n";
            const std::string rotated = new_temp();
            const u64 low_mask = (u64{1} << count) - 1u;
            code += kIndent + "std::uint64_t " + rotated + " = (" +
                    shifted + " >> " + detail::format_u32_literal(count) + ") | ((" + shifted +
                    " & " + hex_u64(low_mask) + ") << " +
                    detail::format_u32_literal(33u - count) + ");\n";
            const std::string result_expr =
                "static_cast<std::uint32_t>(" + rotated + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, result_expr);
                result = plan.result_temp;
            }
            const std::string written =
                plan.need_result ? result : result_expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            store_info(FlagKind::Rcr, 32, count,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(), result, cf_in);
            break;
        }
        case Op::Sahf: {
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp,
                            "((eax >> 0x00000008u) & 0x000000ffu)");
            }
            store_info(FlagKind::Sahf, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(), std::string(), std::string());
            break;
        }
        case Op::Xlat: {
            if (!assign_gpr({RegClass::Gpr8, 0},
                            "rt::rd8((ebx + (eax & 0x000000ffu)))", code,
                            fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc: {
            const Operand& dst = insn.operands[0];
            const Operand& bit_op = insn.operands[1];
            std::string index;
            if (bit_op.kind == OperandKind::Imm) {
                index = detail::format_u32_literal(static_cast<u32>(bit_op.imm));
            } else {
                ReadResult bit_reg = read_reg(bit_op.reg);
                if (!bit_reg.ok) return fail(bit_reg.reason, bit_reg.detail);
                index = mask_expr(bit_reg.expr, 32);
            }
            const std::string bit_index =
                "(" + index + " & 0x0000001fu)";
            const bool mem_dst = dst.kind == OperandKind::Mem;
            std::string lhs;
            std::string address;
            const char* segment = nullptr;
            if (mem_dst) {
                const MemPlan mem_plan = plan_memory(insn, dst, false);
                if (!mem_plan.ok) {
                    return fail(mem_plan.reason, mem_plan.detail);
                }
                if (mem_plan.kind == MemPlan::Kind::Segment) {
                    segment = segment_helper_name(mem_plan.segment);
                    if (segment == nullptr) {
                        return fail(Reason::SegmentOverride,
                                    "segment helper unavailable");
                    }
                } else if (mem_plan.kind != MemPlan::Kind::General) {
                    return fail(Reason::FormUnsupported,
                                "bit test memory form");
                }
                const std::string word_offset =
                    "(static_cast<std::uint32_t>(static_cast<std::int32_t>(" +
                    index + ") >> 0x00000005u) * 0x00000004u)";
                address =
                    "(" + read_address(dst.mem) + " + " + word_offset + ")";
                const std::string old = new_temp();
                if (segment == nullptr) {
                    code += kIndent + "std::uint32_t " + old +
                            " = rt::rd32(" + address + ");\n";
                } else {
                    code += kIndent + "std::uint32_t " + old +
                            " = rt::" + std::string(segment) + "_read32(" +
                            address + ");\n";
                }
                lhs = old;
            } else {
                ReadResult lhs_reg = read_reg(dst.reg);
                if (!lhs_reg.ok) {
                    return fail(lhs_reg.reason, lhs_reg.detail);
                }
                lhs = mask_expr(lhs_reg.expr, 32);
            }
            const std::string bit_expr =
                "((" + lhs + " >> " + bit_index +
                ") & 0x00000001u)";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, bit_expr);
                result = plan.result_temp;
            }
            if (insn.op != Op::Bt) {
                const std::string mask =
                    "(0x00000001u << " + bit_index + ")";
                std::string modified;
                if (insn.op == Op::Bts) {
                    modified = "(" + lhs + " | " + mask + ")";
                } else if (insn.op == Op::Btr) {
                    modified = "(" + lhs + " & ~" + mask + ")";
                } else {
                    modified = "(" + lhs + " ^ " + mask + ")";
                }
                if (mem_dst) {
                    const std::string written =
                        "static_cast<std::uint32_t>(" + modified + ")";
                    if (segment == nullptr) {
                        code += kIndent + "rt::wr32(" + address + ", " +
                                written + ");\n";
                    } else {
                        code += kIndent + "rt::" + std::string(segment) +
                                "_write32(" + address + ", " + written +
                                ");\n";
                    }
                } else if (!assign_gpr(dst.reg, modified, code, fail_reason,
                                       fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            store_info(FlagKind::Bt, 32, 0, std::string(), std::string(),
                       result, std::string());
            break;
        }
        case Op::Cwde: {
            code += kIndent +
                    "eax = static_cast<std::uint32_t>("
                    "static_cast<std::int32_t>("
                    "static_cast<std::int16_t>(eax & 0x0000ffffu)));\n";
            break;
        }
        case Op::Cbw: {
            const std::string expr =
                "static_cast<std::uint32_t>(static_cast<std::int32_t>("
                "static_cast<std::int8_t>(eax & 0x000000ffu)))";
            if (!assign_gpr({RegClass::Gpr16, 0}, expr, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Cwd: {
            const std::string expr =
                "((eax & 0x00008000u) ? 0x0000ffffu : 0x00000000u)";
            if (!assign_gpr({RegClass::Gpr16, 2}, expr, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Bswap: {
            const Operand& dst = insn.operands[0];
            ReadResult old = read_reg(dst.reg);
            if (!old.ok) return fail(old.reason, old.detail);
            const std::string x = mask_expr(old.expr, 32);
            const std::string expr =
                "static_cast<std::uint32_t>(((" + x +
                " & 0x000000ffu) << 0x00000018u) | ((" + x +
                " & 0x0000ff00u) << 0x00000008u) | ((" + x +
                " & 0x00ff0000u) >> 0x00000008u) | ((" + x +
                " & 0xff000000u) >> 0x00000018u))";
            if (!assign_gpr(dst.reg, expr, code, fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Imul: {
            if (insn.operand_count == 1) {
                const Operand& src = insn.operands[0];
                ReadResult rhs = read_operand(src, insn, false);
                if (!rhs.ok) return fail(rhs.reason, rhs.detail);
                std::string lhs_val = "eax";
                std::string rhs_val = mask_expr(rhs.expr, 32);
                if (plan.need_lhs) {
                    assign_temp(plan.lhs_temp, lhs_val);
                    lhs_val = plan.lhs_temp;
                }
                if (plan.need_rhs) {
                    assign_temp(plan.rhs_temp, rhs_val);
                    rhs_val = plan.rhs_temp;
                }
                const std::string product = new_temp();
                code += kIndent + "std::int64_t " + product +
                        " = static_cast<std::int64_t>("
                        "static_cast<std::int32_t>(" +
                        lhs_val + ")) * static_cast<std::int64_t>("
                        "static_cast<std::int32_t>(" +
                        rhs_val + "));\n";
                const std::string low_expr =
                    "static_cast<std::uint32_t>(static_cast<std::uint64_t>(" +
                    product + ") & 0xffffffffu)";
                std::string result;
                if (plan.need_result) {
                    assign_temp(plan.result_temp, low_expr);
                    result = plan.result_temp;
                }
                code += kIndent + "eax = " +
                        (plan.need_result ? result : low_expr) + ";\n";
                code += kIndent +
                        "edx = static_cast<std::uint32_t>("
                        "static_cast<std::uint64_t>(" +
                        product + ") >> 0x00000020u);\n";
                store_info(FlagKind::Imul, 32, 0,
                           plan.need_lhs ? plan.lhs_temp : std::string(),
                           plan.need_rhs ? plan.rhs_temp : std::string(),
                           plan.need_result ? plan.result_temp : std::string(),
                           std::string());
                break;
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const u8 width = dst.width_bits;
            std::string lhs_val;
            std::string rhs_val;
            if (insn.operand_count == 2) {
                ReadResult lhs = read_operand(dst, insn, false);
                if (!lhs.ok) return fail(lhs.reason, lhs.detail);
                ReadResult rhs = read_operand(src, insn, false);
                if (!rhs.ok) return fail(rhs.reason, rhs.detail);
                lhs_val = mask_expr(lhs.expr, width);
                rhs_val = mask_expr(rhs.expr, width);
            } else {
                ReadResult lhs = read_operand(src, insn, false);
                if (!lhs.ok) return fail(lhs.reason, lhs.detail);
                lhs_val = mask_expr(lhs.expr, width);
                rhs_val = detail::format_u32_literal(
                    static_cast<u32>(insn.operands[2].imm) & width_mask(width));
            }
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            const std::string product_expr =
                "(" + lhs_val + " * " + rhs_val + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, product_expr);
                result = plan.result_temp;
            }
            const std::string written =
                plan.need_result ? result : product_expr;
            if (!assign_gpr(dst.reg, written, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            store_info(FlagKind::Imul, width, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
            break;
        }
        case Op::Mul: {
            const Operand& src = insn.operands[0];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string product = new_temp();
            code += kIndent + "std::uint64_t " + product +
                    " = static_cast<std::uint64_t>(eax) * "
                    "static_cast<std::uint64_t>(" +
                    mask_expr(value.expr, 32) + ");\n";
            std::string high;
            if (plan.need_result) {
                high = plan.result_temp;
                assign_temp(high, "static_cast<std::uint32_t>(" + product +
                                      " >> 0x00000020u)");
            } else {
                high = new_temp();
                code += kIndent + "std::uint32_t " + high +
                        " = static_cast<std::uint32_t>(" + product +
                        " >> 0x00000020u);\n";
            }
            code += kIndent + "eax = static_cast<std::uint32_t>(" + product +
                    " & 0xffffffffu);\n";
            code += kIndent + "edx = " + high + ";\n";
            store_info(FlagKind::Mul, 32, 0, std::string(), std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
            break;
        }
        case Op::Div:
        case Op::Idv: {
            const Operand& src = insn.operands[0];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string res = new_temp();
            code += kIndent + "rt::div_result " + res + " = rt::" +
                    (insn.op == Op::Div ? "udiv32" : "sdiv32") + "(edx, eax, " +
                    mask_expr(value.expr, 32) + ");\n";
            code += kIndent + "eax = " + res + ".quotient;\n";
            code += kIndent + "edx = " + res + ".remainder;\n";
            break;
        }
        case Op::Setcc: {
            const Operand& dst = insn.operands[0];
            const ConsumerPlan& cp = consumer_plans_[index];
            if (!cp.analyzed) {
                return fail(Reason::FlagPrevNoProduce,
                            "setcc flag source was not planned");
            }
            if (!cp.ok) return fail(cp.reason, cp.detail);
            std::string condition;
            if (!condition_from_plan(index, &condition)) {
                return fail(Reason::FlagPrevNoProduce,
                            "setcc condition could not be formed");
            }
            const std::string value =
                "((" + strip_outer_parens(condition) + ") ? 0x00000001u : "
                "0x00000000u)";
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, value, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, value, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            break;
        }
        case Op::Push: {
            const Operand& src = insn.operands[0];
            std::string value;
            if (src.kind == OperandKind::Imm) {
                value = detail::format_u32_literal(static_cast<u32>(src.imm));
            } else {
                ReadResult read = read_operand(src, insn, false);
                if (!read.ok) return fail(read.reason, read.detail);
                value = read.expr;
                if (src.width_bits == 16) {
                    value = "(" + value + " & 0x0000ffffu)";
                }
            }
            emit_push_snapshot(index, value, code);
            pending_.push_back(pending_from_index(index));
            break;
        }
        case Op::Pop: {
            if (pending_.empty() || pending_.back().is_addr_slot) {
                if (pending_.empty() && index < caller_cleanup_discard_.size() &&
                    caller_cleanup_discard_[index]) {
                    // A cross-block caller-cleanup slot whose pop target was
                    // proven dead (or an ambiguous join slot for a dead
                    // volatile register): consume the stack slot and discard
                    // the value. Never read an unmaterialized cross-block
                    // snapshot here.
                    if (!is_plain_r32_pop(insn, nullptr)) {
                        return fail(Reason::PopWithoutPush,
                                    "discard pop is not r32");
                    }
                    code += kIndent + "// " +
                            comment_safe("caller-cleanup discard: " +
                                         insn.mnemonic + " @" +
                                         detail::format_ea_upper(insn.ea)) +
                            "\n";
                    break;
                }
                const CallerCleanupPhi phi_slot =
                    index < caller_cleanup_phi_.size()
                        ? caller_cleanup_phi_[index]
                        : CallerCleanupPhi{};
                if (phi_slot.block != kNpos && phi_slot.slot != kNpos) {
                    if (!is_plain_r32_pop(insn, nullptr)) {
                        return fail(Reason::PopWithoutPush,
                                    "caller-cleanup phi pop is not r32");
                    }
                    if (phi_slot.block >= blocks_.size() ||
                        phi_slot.block >= pending_merge_join_.size() ||
                        !pending_merge_join_[phi_slot.block] ||
                        phi_slot.block >= pending_merge_arity_.size() ||
                        phi_slot.slot >= pending_merge_arity_[phi_slot.block]) {
                        return fail(Reason::PopWithoutPush,
                                    "caller-cleanup phi not declared");
                    }
                    const std::string value =
                        pending_phi_name(blocks_[phi_slot.block].start,
                                         phi_slot.slot);
                    const Operand& dst = insn.operands[0];
                    if (!assign_gpr(dst.reg, value, code, fail_reason,
                                    fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                    break;
                }
                const std::size_t push_index =
                    index < caller_cleanup_push_.size()
                        ? caller_cleanup_push_[index]
                        : kNpos;
                if (push_index == kNpos || !is_plain_r32_pop(insn, nullptr)) {
                    return fail(Reason::PopWithoutPush,
                                "pop with no matching push");
                }
                if (push_index >= insn_push_temp_.size() ||
                    insn_push_temp_[push_index] == kNpos) {
                    return fail(Reason::PopWithoutPush,
                                "caller-cleanup snapshot not materialized");
                }
                const std::string value =
                    "p" + std::to_string(insn_push_temp_[push_index]);
                const Operand& dst = insn.operands[0];
                if (!assign_gpr(dst.reg, value, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
                break;
            }
            const PendingEntry entry = pending_.back();
            const Operand& dst = insn.operands[0];
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, pending_entry_value_expr(entry), code,
                                fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else if (dst.kind == OperandKind::Mem) {
                if (!write_memory(dst, pending_entry_value_expr(entry), insn,
                                  code, fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                return fail(Reason::FormUnsupported, "pop operand");
            }
            pending_.pop_back();
            break;
        }
        default:
            return fail(Reason::OpUnsupported,
                        std::string("unsupported op ") + op_name(insn.op));
    }
    out += code;
    return true;
}

void Lowerer::emit_body(std::string* body) {
    emit_active_ = true;
    if (frame_buffer_mode_) {
        // The dual host-frame_buf + FrameScope(0) shape of dyn-alloca frame
        // images is unified into one guest frame storage declared once in
        // run() (FrameScope(D) + frame_buf + dyn_esp).
        if (!(uses_dyn_alloca_16_ && std_stack_anchors_active())) {
            const std::uint64_t buf_size =
                frame_total_bytes_ > frame_bytes_ ? frame_total_bytes_
                                                  : frame_bytes_;
            if (buf_size <= kMaxFrameBytes) {
                *body += kIndent + "alignas(16) std::uint8_t frame_buf[" +
                         hex_compact(buf_size) + "] = {};\n";
            } else {
                // Host-stack safety cap: large clean address-taken/indexed frames
                // live in the guest frame stack via FrameScope rather than host
                // stack frame_buf[] or promoted 4-byte scalars.
                *body += kIndent + "rt::FrameScope frame_scope(" +
                         detail::format_u32_literal(static_cast<u32>(buf_size)) + ");\n";
                *body += kIndent +
                         "std::uint8_t* const frame_buf = " +
                         (legacy_frame_buffer_mode_
                              ? std::string("rt::frame_buf_ptr(")
                              : std::string("rt::frame_buf_ptr_uninit(")) +
                         detail::format_u32_literal(static_cast<u32>(buf_size)) + ");\n";
            }
        }
        for (const auto& [stack_off, slot] : fuzzy_sp_arg_buf_off_) {
            u32 decl_width = 32;
            if (!find_declared_stack_param(stack_off, &decl_width)) continue;
            const u8 emit_bits = decl_width > 32 ? 64u : 32u;
            if (emit_bits != slot.width_bits) continue;
            const std::string name = "arg" + std::to_string(stack_off / 4u);
            *body += kIndent + "rt::frame_wr" +
                     std::to_string(static_cast<unsigned>(slot.width_bits)) +
                     "(frame_buf, " + hex_compact(slot.offset) + ", " + name +
                     ");\n";
        }
    }
    if (packed_args_active_) {
        *body += kIndent + "alignas(16) std::uint8_t packed_args[" +
                 hex_compact(packed_args_bytes_) + "] = {};\n";
        for (const auto& [stack_off, slot] : packed_args_slots_) {
            const std::string name = "arg" + std::to_string(stack_off / 4u);
            *body += kIndent + "rt::frame_wr" +
                     std::to_string(static_cast<unsigned>(slot.width_bits)) +
                     "(packed_args, " + hex_compact(slot.offset) + ", " +
                     name + ");\n";
        }
    }
    // Promoted [ebp-d] slots are real C++ locals. Their guest addresses are
    // rt::addr32(&local_<hex>); stack arguments keep their argN parameters.
    for (const PromotedLocalSlot& slot : promoted_locals_) {
        *body += kIndent + "std::uint" +
                 std::to_string(static_cast<unsigned>(slot.bits)) + "_t " +
                 slot.name + " = 0;\n";
    }
    // Non-parameter registers start at zero; ABI register parameters are the
    // function parameters themselves (same names). No flag variables exist.
    for (const u8 g : kValueGprs) {
        if (!is_abi_param_reg(g)) {
            *body += kIndent + "std::uint32_t " + detail::value_gpr32_name(g) + " = 0;\n";
        }
    }
    // P0.1/P1.6: pN is declared at function scope ONLY when its snapshot is
    // consumed in another block; same-block snapshots are block-local.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (insns_[i].op != Op::Push || states_[i].structural) continue;
        if (!push_cross_[i]) continue;
        if (insn_push_temp_[i] == kNpos) continue;
        *body += kIndent + "std::uint32_t p" +
                 std::to_string(insn_push_temp_[i]) + " = 0;\n";
    }
    // A reactivated caller-cleanup residual slot is written by a later
    // [esp+disp] instruction; its value variable is function-scoped so a
    // pending value that flows across a block edge is always declared.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const u8 lanes = i < retired_reuse_lanes_.size()
                             ? retired_reuse_lanes_[i]
                             : 0;
        for (u8 lane = 0; lane < lanes; ++lane) {
            *body += kIndent + "std::uint32_t " +
                     reuse_slot_name(insns_[i].ea, lane) + " = 0;\n";
        }
    }
    // §15: flag temporaries are declared at function scope only when their
    // consumer is in another (fallthrough) block.
    for (const ProducerPlan& plan : producer_plans_) {
        if (!plan.cross) continue;
        if (!plan.lhs_temp.empty()) {
            *body += kIndent + "std::uint32_t " + plan.lhs_temp + " = 0;\n";
        }
        if (!plan.rhs_temp.empty()) {
            *body += kIndent + "std::uint32_t " + plan.rhs_temp + " = 0;\n";
        }
        if (!plan.result_temp.empty()) {
            *body += kIndent + "std::uint32_t " + plan.result_temp +
                     " = 0;\n";
        }
    }
    // Static x87 stack slots: declare only the fp0..fpN actually referenced
    // by lowered x87 instructions (plus the status word when compare/status
    // instructions are lowered).
    x87_has_lowered_ = false;
    x87_uses_sw_ = false;
    x87_declared_depth_ = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural || states_[i].manual_pre) continue;
        const X87Desc* desc = find_x87_desc(insns_[i].mnemonic);
        const bool double_call =
            desc == nullptr && insns_[i].op == Op::Call &&
            effective_return_kind(call_return_kind(i)) ==
                abi::ReturnKind::Double;
        const bool st0_call =
            desc == nullptr && insns_[i].op == Op::Call &&
            call_st0_input(i) != 0;
        if (desc == nullptr && !double_call && !st0_call) continue;
        // A tainted/unknown height keeps this x87 instruction fail-closed
        // manual; it does not gate the declarations for other blocks.
        const int before =
            i < x87_depth_before_.size() ? x87_depth_before_[i] : -1;
        if (before < 0) continue;
        x87_has_lowered_ = true;
        const int after =
            i < x87_depth_after_.size() ? x87_depth_after_[i] : -1;
        if (before > x87_declared_depth_) {
            x87_declared_depth_ = before;
        }
        if (after > x87_declared_depth_) {
            x87_declared_depth_ = after;
        }
        if (desc != nullptr) {
            const std::string& mnemonic = insns_[i].mnemonic;
            if (mnemonic.rfind("fcom", 0) == 0 ||
                mnemonic.rfind("fucom", 0) == 0 ||
                mnemonic == "fnstsw" || mnemonic == "fstsw") {
                x87_uses_sw_ = true;
            }
        }
    }
    if (x87_declared_depth_ > 8) x87_declared_depth_ = 8;
    if (x87_declared_depth_ > 0) {
        const u8 entry_st0 =
            abi_ != nullptr ? resolution_st0_inputs(*abi_) : 0u;
        *body += kIndent + "double ";
        for (int slot = 0; slot < x87_declared_depth_; ++slot) {
            if (slot != 0) *body += ", ";
            *body += "fp" + std::to_string(slot) + " = ";
            if (slot >= 0 && slot < static_cast<int>(entry_st0)) {
                *body += "st" +
                         std::to_string(static_cast<int>(entry_st0) - 1 -
                                        slot);
            } else {
                *body += "0.0";
            }
        }
        *body += ";\n";
    }
    if (x87_uses_sw_) {
        *body += kIndent + "std::uint16_t fp_sw = 0;\n";
    }
    // Integer MMX registers: mm0..mm7 are plain 64-bit locals, declared only
    // for the registers referenced by MMX instructions that actually lower.
    std::uint8_t mmx_used = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural || states_[i].manual_pre) continue;
        if (!is_mmx_instruction(insns_[i])) continue;
        for (u8 k = 0; k < insns_[i].operand_count; ++k) {
            const Operand& operand = insns_[i].operands[k];
            if (operand.kind == OperandKind::Reg &&
                operand.reg.cls == RegClass::Mm &&
                operand.reg.index < 8) {
                mmx_used |= static_cast<std::uint8_t>(1u << operand.reg.index);
            }
        }
    }
    for (u8 r = 0; r < 8; ++r) {
        if ((mmx_used & static_cast<std::uint8_t>(1u << r)) != 0) {
            *body += kIndent + "std::uint64_t mm" +
                     std::to_string(static_cast<unsigned>(r)) + " = 0;\n";
        }
    }
    // Acyclic equal-arity join slots: declared at function scope (before every
    // L_ label) so every predecessor edge can assign them before its goto.
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!pending_merge_join_[b]) continue;
        for (std::size_t i = 0; i < pending_merge_arity_[b]; ++i) {
            *body += kIndent + "std::uint32_t " +
                     pending_phi_name(blocks_[b].start, i) + " = 0;\n";
        }
    }
    for (const std::string& var : flag_phi_decls_) {
        *body += kIndent + "bool " + var + " = false;\n";
    }

    // Blocks are emitted in address order. A collapsed multi-range function
    // can own an out-of-line chunk below its entry EA; without an explicit
    // jump the generated function would start in that chunk instead of at
    // the entry block. Enter through the entry label whenever it is not the
    // first emitted block.
    if (entry_block_ != kNpos && entry_block_ < blocks_.size() &&
        entry_block_ != 0) {
        *body += kIndent + "goto " + label_for(blocks_[entry_block_].start) +
                 ";\n";
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        // A block with no path from the entry through the emitted CFG is dead
        // code: MSVC SEH/C++ exception funclets, shared out-of-line chunks
        // and orphaned tails are decoded into the function's ranges but no
        // direct edge reaches them (calls only fall through here; local
        // subroutine entries are inlined at their reachable call site).
        // Emitting manual traps for dead blocks would report lowering gaps
        // that no execution can reach, so omit them entirely. A block that
        // only becomes reachable through an indirect jump is also dead here:
        // that dispatch site itself is a manual trap or a tail-call exit.
        if (!blocks_[b].reachable) continue;
        const Block& block = blocks_[b];
        current_block_ = b;
        cur_x87_depth_ = x87_block_in_[b];
        pending_.clear();
        for (const PendingRef& ref : pending_in_[b]) {
            pending_.push_back(pending_from_ref(ref));
        }
        std::string block_text;
        bool terminated = false;
        // Reachable MSVC C++ EH funclet tail (same exact shape as the dead
        // block predicate, without the "block must be unreachable" guard):
        // emit the structured abort for the whole block before lowering any
        // of its instructions, so a handler-stub entry load never becomes an
        // EspRelative manual spot.
        if (block.end > block.begin &&
            is_cxx_frame_handler3_funclet_tail_shape(block.end - 1)) {
            emit_eh_unimplemented(block_text, kCxxFrameHandler3Ea,
                                  "___CxxFrameHandler3");
            result_.notes.push_back("seh_handler_reachable");
            pending_.clear();
            terminated = true;
        }
        for (std::size_t i = block.begin; i < block.end && !terminated; ++i) {
            const DecodedInsn& insn = insns_[i];
            cur_x87_depth_ = x87_depth_before_[i];
            if (states_[i].structural) {
                if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    if (i < esp_cleanup_ok_.size() && esp_cleanup_ok_[i]) {
                        const std::size_t take =
                            i < esp_pending_take_.size()
                                ? esp_pending_take_[i]
                                : 0;
                        if (take > 0 &&
                            !try_pop_pending_words(pending_, take)) {
                            clear_pending_with_spots(
                                insn.ea,
                                "pending push cleared by stack update",
                                block_text);
                        }
                    } else if (!(plain_add_esp_cleanup_delta(insn, &words) &&
                                 try_pop_pending_words(pending_, words))) {
                        clear_pending_with_spots(
                            insn.ea, "pending push cleared by stack update",
                            block_text);
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    materialize_reserve_slots(i, block_text);
                }
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    materialize_esp_slots(esp_it->second);
                }
                if (states_[i].save_pop) {
                    const u8 reg = states_[i].save_pop_reg;
                    if (is_value_gpr_index(reg) && !is_abi_param_reg(reg)) {
                        block_text += kIndent + std::string(detail::value_gpr32_name(reg)) +
                                      " = 0;\n";
                    }
                }
                continue;
            }
            if (states_[i].structural_noop) {
                continue;
            }
            // A reachable `mov esp, [ebp-d]` (SEH handler frame restore on a
            // live path) is upgraded from the FrameModified manual spot to a
            // structured abort. `is_unreachable_frame_reset` keeps its
            // unreachable-only semantics.
            if (is_reachable_frame_reset(i)) {
                emit_eh_unimplemented(block_text, insn.ea,
                                      "seh_handler_reachable");
                result_.notes.push_back("seh_handler_reachable");
                pending_.clear();
                terminated = true;
                break;
            }
            if (insn.op == Op::Jmp || insn.op == Op::Jcc ||
                insn.op == Op::Ret || insn.op == Op::Int3) {
                handle_control(b, i, block_text);
                terminated = true;
                break;
            }
            if (states_[i].manual_pre) {
                handle_manual_instruction(i, states_[i].pre_reason,
                                          states_[i].pre_detail, block_text);
                continue;
            }
            if (i < retired_reuse_lanes_.size() &&
                retired_reuse_lanes_[i] != 0) {
                const std::size_t lanes = retired_reuse_lanes_[i];
                for (std::size_t q = 0; q < lanes; ++q) {
                    pending_.insert(
                        pending_.begin() + static_cast<std::ptrdiff_t>(q),
                        pending_from_ref(
                            pending_ref_from_reuse(i, lanes - 1 - q)));
                }
            }
            if (insn.op == Op::Call) {
                if (insn.branch == BranchKind::Direct) {
                    if (emit_direct_call(i, block_text)) {
                        terminated = true;
                        break;
                    }
                } else {
                    emit_indirect_call(i, block_text);
                }
                continue;
            }
            Reason fail_reason = Reason::OpUnsupported;
            std::string fail_detail;
            if (!lower_instruction(i, block_text, &fail_reason, &fail_detail)) {
                handle_manual_instruction(i, fail_reason, fail_detail,
                                          block_text);
            }
        }
        cur_x87_depth_ = x87_block_out_[b];
        if (!terminated) {
            const std::size_t fallthrough = fallthrough_block(b);
            if (fallthrough != kNpos) {
                emit_pending_merge_edge(b, fallthrough, block_text, kIndent);
                emit_flag_phi_edge(b, fallthrough, block_text, kIndent);
                block_text += kIndent + "goto " +
                              label_for(blocks_[fallthrough].start) + ";\n";
            } else {
                emit_return_value(block_text);
                note_fallthrough_ = true;
            }
        }
        const bool trap_terminal =
            block.end > block.begin &&
            insns_[block.end - 1].flow == FlowClass::Trap;
        const bool noreturn_call_terminal = is_noreturn_block_end(b);
        if (trap_terminal || noreturn_call_terminal) {
            // The block ends in a noreturn rt::trap or a known-noreturn direct
            // call that was actually emitted. Pending argument pushes left on
            // the unobservable stack are dead state, not unresolved cross-block
            // pushes (no manual spot/trap is emitted).
            pending_.clear();
        } else if (!pending_.empty()) {
            const auto same_pending_identity = [&](const std::size_t succ) {
                if (succ >= pending_in_.size() ||
                    pending_in_[succ].size() != pending_.size()) {
                    return false;
                }
                for (std::size_t k = 0; k < pending_.size(); ++k) {
                    const PendingRef& ref = pending_in_[succ][k];
                    const PendingEntry& entry = pending_[k];
                    if (ref.kind == PendingRef::Kind::Push) {
                        if (entry.push_index != ref.push_index) return false;
                    } else {
                        if (entry.push_index != kNpos) return false;
                        if (entry.value != pending_from_ref(ref).value) {
                            return false;
                        }
                    }
                }
                return true;
            };
            bool propagated = false;
            for (const std::size_t succ : block.succ) {
                if (succ < pending_merge_join_.size() &&
                    pending_merge_join_[succ] &&
                    pending_merge_arity_[succ] == pending_.size()) {
                    propagated = true;
                    break;
                }
                if (same_pending_identity(succ)) {
                    propagated = true;
                    break;
                }
            }
            if (!propagated) {
                clear_pending_with_spots(
                    insns_[block.end - 1].ea,
                    "pending push not consumed before block end", block_text);
            }
        }
        *body += label_for(block.start) + ": {\n";
        *body += block_text;
        *body += "}\n";
    }
    emit_active_ = false;
}

void Lowerer::plan_packed_stack_args() {
    packed_args_active_ = false;
    packed_args_base_off_ = 0;
    packed_args_bytes_ = 0;
    packed_args_slots_.clear();
    if (!have_abi_ || abi_ == nullptr || !frame_recognized()) return;

    std::vector<std::pair<u32, u8>> declared;
    if (!abi_->stack_params.empty()) {
        declared.reserve(abi_->stack_params.size());
        for (const auto& arg : abi_->stack_params) {
            const u8 bits = arg.width_bits > 32 ? 64u : 32u;
            declared.emplace_back(arg.stack_off, bits);
        }
    } else {
        declared.reserve(abi_->stack_offsets.size());
        for (const u32 off : abi_->stack_offsets) {
            declared.emplace_back(off, u8{32});
        }
    }
    if (declared.size() < 2) return;
    std::sort(declared.begin(), declared.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::pair<u32, u8>> dedup;
    dedup.reserve(declared.size());
    for (const auto& [off, bits] : declared) {
        if (!dedup.empty() && dedup.back().first == off) {
            if (bits > dedup.back().second) dedup.back().second = bits;
        } else {
            dedup.emplace_back(off, bits);
        }
    }
    if (dedup.size() < 2) return;

    bool any_taken = false;
    u32 min_taken_off = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural || insns_[i].op != Op::Lea) continue;
        const DecodedInsn& insn = insns_[i];
        for (u8 oi = 0; oi < insn.operand_count; ++oi) {
            if (insn.operands[oi].kind != OperandKind::Mem) continue;
            const MemOperand& mem = insn.operands[oi].mem;
            if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
                mem.has_index || mem.disp < 8 ||
                !(mem.base.index == 5 ||
                  (fuzzy_sp_aligned() && mem.base.index == 3))) {
                continue;
            }
            u32 stack_off = 0;
            u8 byte_offset = 0;
            u32 decl_width = 32;
            if (classify_stack_arg_lea(mem, &stack_off, &byte_offset) &&
                find_declared_stack_param(stack_off, &decl_width)) {
                any_taken = true;
                if (stack_off < min_taken_off) min_taken_off = stack_off;
            }
        }
    }

    const u32 max_decl_off = dedup.back().first;
    std::uint64_t max_decl_end = 0;
    for (const auto& [off, bits] : dedup) {
        const std::uint64_t end =
            static_cast<std::uint64_t>(off) + (bits / 8u);
        if (end > max_decl_end) max_decl_end = end;
    }
    if (!any_taken || min_taken_off >= max_decl_off) return;
    if (max_decl_end <= min_taken_off) return;

    const std::uint64_t raw_bytes = max_decl_end - min_taken_off;
    const std::uint64_t aligned_bytes = (raw_bytes + 15u) & ~std::uint64_t{15};
    if (aligned_bytes == 0 || aligned_bytes > kMaxFrameBytes) return;

    packed_args_active_ = true;
    packed_args_base_off_ = min_taken_off;
    packed_args_bytes_ = static_cast<u32>(aligned_bytes);
    for (const auto& [off, bits] : dedup) {
        if (off >= min_taken_off) {
            packed_args_slots_[off] =
                PackedArgSlot{off - min_taken_off, bits};
        }
    }
    if (!fuzzy_sp_arg_buf_off_.empty()) {
        for (auto it = fuzzy_sp_arg_buf_off_.begin();
             it != fuzzy_sp_arg_buf_off_.end();) {
            if (it->first >= min_taken_off) {
                it = fuzzy_sp_arg_buf_off_.erase(it);
            } else {
                ++it;
            }
        }
        if (fuzzy_sp_arg_buf_off_.empty()) {
            frame_total_bytes_ = frame_bytes_;
        }
    }
}

EmitResult Lowerer::run() {
    abi_ = in_.abi;
    have_abi_ = abi_ != nullptr && abi_->generated;
    signature_ = render_signature(in_.entry_ea, have_abi_ ? abi_ : nullptr);
    overrides_.clear();
    for (const IndirectOverride& ov : in_.indirect_overrides) {
        overrides_[ov.call_ea] = &ov;
    }
    conflict_slots_.assign(in_.indirect_conflict_slots.begin(),
                           in_.indirect_conflict_slots.end());
    // Defensive: callers are required to pass ascending slots (the lookup
    // uses binary_search); sort and deduplicate here anyway.
    std::sort(conflict_slots_.begin(), conflict_slots_.end());
    conflict_slots_.erase(
        std::unique(conflict_slots_.begin(), conflict_slots_.end()),
        conflict_slots_.end());

    // A pure IAT thunk (`FF 25 <slot>`) with a manifest fixed_stdcall shim
    // contract is emitted as a direct forwarder. The driver aligns the ABI
    // entry to the contract stack slots (arg0..argN-1); the same shape is
    // checked here. Every other import thunk keeps the whole-manual fallback.
    if (in_.import_thunk && in_.index != nullptr &&
        in_.target_index != nullptr && have_abi_ && abi_ != nullptr) {
        const auto& thunks = in_.index->imports;
        const auto thunk_it = std::lower_bound(
            thunks.begin(), thunks.end(), in_.entry_ea,
            [](const EmitImportThunk& entry, guest_ea value) {
                return entry.entry_ea < value;
            });
        if (thunk_it != thunks.end() &&
            thunk_it->entry_ea == in_.entry_ea) {
            const EmitImportContract* contract =
                find_import_contract(thunk_it->slot_ea);
            if (contract != nullptr && !contract->shim_name.empty() &&
                !contract->is_cdecl_varargs &&
                contract->state == ImportContractState::Usable &&
                contract->stack_slots <= 16 &&
                !target_abs_slot_written(contract->slot_ea)) {
                bool shape_ok = true;
                if (abi_->stack_params.empty()) {
                    shape_ok =
                        abi_->stack_offsets.size() == contract->stack_slots;
                    for (std::size_t k = 0;
                         shape_ok && k < contract->stack_slots; ++k) {
                        if (abi_->stack_offsets[k] != k * 4u) shape_ok = false;
                    }
                } else {
                    shape_ok = abi_->stack_params.size() ==
                               contract->stack_slots;
                    for (std::size_t k = 0;
                         shape_ok && k < contract->stack_slots; ++k) {
                        const abi::BodyStackArg& arg = abi_->stack_params[k];
                        if (arg.stack_off != k * 4u ||
                            arg.width_bits != 32) {
                            shape_ok = false;
                        }
                    }
                }
                if (shape_ok) {
                    EmitResult result;
                    result.status = EmitStatus::EmittedAuto;
                    std::string text;
                    if (opt_.comments) {
                        text += comment_safe(header_comment(result.status));
                    }
                    text += signature_ + "\n{\n";
                    text += kIndent;
                    text += "return rt::shim_" + contract->shim_name + "(";
                    for (u32 k = 0; k < contract->stack_slots; ++k) {
                        if (k != 0) text += ", ";
                        text += "arg" + std::to_string(k);
                    }
                    text += ");\n}\n\n";
                    result.definition = std::move(text);
                    ImportUse use;
                    use.slot_ea = contract->slot_ea;
                    use.arity = contract->stack_slots;
                    use.shim_name = contract->shim_name;
                    result.imports.push_back(use);
                    result.decoded_insns = 0;
                    result.lowered_insns = 0;
                    return result;
                }
            }
        }
    }
    if (in_.import_thunk) {
        return make_whole(Reason::ImportThunkBody,
                          "import thunk body is not lowered", 0);
    }
    if (in_.abi_denied) {
        return make_whole(Reason::AbiUnsupported,
                          "manual DENY: " + std::string(in_.deny_reason), 0);
    }
    if (!have_abi_) {
        std::string detail = "body ABI is not generated";
        if (abi_ != nullptr && !abi_->unsupported_reason.empty()) {
            detail += ": " + abi_->unsupported_reason;
        }
        return make_whole(Reason::AbiUnsupported, detail, 0);
    }

    if (!decode_ranges()) {
        const bool decode_failure = result_.detail.rfind("decode ", 0) == 0;
        return make_whole(decode_failure ? Reason::DecodeFailed
                                         : Reason::CfgFailed,
                          result_.detail, insns_.size());
    }
    analyze_switch_jumps();
    if (!build_blocks()) {
        return make_whole(Reason::CfgFailed, "cannot build blocks",
                          insns_.size());
    }
    compute_reachability();
    structural_analysis();
    analyze_stack_relations();
    if (dynamic_frame_probe_ea_ == 0) {
        for (std::size_t i = 0; i < insns_.size(); ++i) {
            if (states_[i].structural) continue;
            const DecodedInsn& insn = insns_[i];
            if (insn.op == Op::Call && insn.branch == BranchKind::Direct &&
                insn.branch_target && *insn.branch_target == kAllocaProbeEa) {
                dynamic_frame_probe_ea_ = insn.ea;
                break;
            }
        }
    }
    analyze_esp_slot_addrs();
    for (const EspSlotAlloc& alloc : esp_slot_allocs_) {
        if (alloc.sub_index < states_.size() && alloc.is_aligned_4) {
            states_[alloc.sub_index].clears_pending = false;
        }
    }
    plan_frame_usage();
    plan_packed_stack_args();
    {
        const u32 old_frame_bytes = frame_bytes_;
        u32 cur_neg = frame_bytes_;
        for (EspSlotAlloc& alloc : esp_slot_allocs_) {
            cur_neg += alloc.bytes;
            alloc.frame_neg_offset = cur_neg;
        }
        bool any_esp_slot_use = !esp_slot_by_mov_.empty();
        if (!any_esp_slot_use && !esp_slot_allocs_.empty()) {
            for (const DecodedInsn& insn : insns_) {
                if (is_lea_esp_esp(insn)) continue;
                for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                    if (insn.operands[oi].kind == OperandKind::Mem &&
                        insn.operands[oi].mem.has_base &&
                        insn.operands[oi].mem.base.cls == RegClass::Gpr32 &&
                        insn.operands[oi].mem.base.index == 4) {
                        any_esp_slot_use = true;
                        break;
                    }
                }
                if (any_esp_slot_use) break;
            }
        }
        if (cur_neg > old_frame_bytes &&
            (!frame_buffer_mode_ || any_esp_slot_use)) {
            const u32 aligned_neg = (cur_neg + 15u) & ~15u;
            const u32 delta = aligned_neg - old_frame_bytes;
            frame_bytes_ = aligned_neg;
            if (frame_buffer_mode_) {
                frame_arg_base_ += delta;
                frame_total_bytes_ += delta;
                for (auto& [off, slot] : fuzzy_sp_arg_buf_off_) {
                    slot.offset += delta;
                }
            }
        }
    }
    analyze_esp_depth();
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural) continue;
        check_instruction(i);
    }
    invalidate_reserve_candidates();
    analyze_indirect_targets();
    analyze_flags();
    compute_pending_flow();
    const EmitResult reserve_saved_result = result_;
    analyze_indirect_calls();
    // A recognized reserve extension must be fully consumed (or follow the
    // existing caller-cleanup surplus model) by its call(s). Anything
    // unproven falls back to the ordinary clearing sub esp before emission.
    for (std::size_t pass = 0; pass <= insns_.size(); ++pass) {
        std::vector<std::size_t> invalid;
        for (std::size_t i = 0; i < insns_.size(); ++i) {
            if (states_[i].reserve_slots == 0) continue;
            if (!reserve_block_consumed(i)) {
                invalid.push_back(i);
            }
        }
        if (invalid.empty()) break;
        for (const std::size_t i : invalid) {
            invalidate_reserve_owner(i);
        }
        result_ = reserve_saved_result;
        compute_pending_flow();
        analyze_indirect_calls();
    }
    // Static x87 height depends on the resolved return kind of every call
    // (direct and indirect plans), so it runs after analyze_indirect_calls().
    analyze_x87_heights();
    analyze_indirect_tail_jumps();
    compute_push_usage();
    analyze_gpr_definitions();

    std::string body;
    emit_body(&body);
    FrameUsage frame_usage = scan_frame_usage(body);
    if (frame_usage.uses_frame) {
        std::uint64_t bytes = frame_bytes_;
        if (bytes < 16u) bytes = 16u;
        if (frame_usage.frame_bytes > bytes) {
            bytes = frame_usage.frame_bytes;
        }
        frame_usage.frame_bytes = static_cast<u32>(bytes);
    }

    // A record may only name a site the emitted code can reach; dead-block
    // analysis records are dropped with the dead block itself.
    const auto site_is_reachable = [&](guest_ea site_ea) {
        const auto it = index_by_ea_.find(site_ea);
        if (it == index_by_ea_.end()) return true;
        const std::size_t bb = block_of_insn(it->second);
        if (bb == kNpos || bb >= blocks_.size()) return true;
        return blocks_[bb].reachable;
    };

    // S2c: one record per emitted indirect call site (EA order).
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op != Op::Call || insn.branch == BranchKind::Direct) {
            continue;
        }
        if (!site_is_reachable(insn.ea)) continue;
        const IndirectPlan plan =
            i < indirect_plans_.size() ? indirect_plans_[i]
                                       : IndirectPlan{};
        if (!plan.valid) continue;
        IndirectCallRecord rec;
        rec.call_ea = insn.ea;
        rec.target_ea = plan.target_ea;
        rec.has_abs_target = plan.has_abs_target;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.target_kind = plan.target_kind;
        rec.ecx = plan.ecx;
        rec.edx = plan.edx;
        rec.eax = plan.eax;
        rec.ebx = plan.ebx;
        rec.esi = plan.esi;
        rec.edi = plan.edi;
        rec.stack_args = plan.stack_args;
        rec.status = plan.status;
        rec.reason = plan.reason;
        rec.target_resolution = plan.target_resolution;
        rec.abi_source = plan.abi_source;
        rec.resolved_ea = plan.resolved_ea;
        std::string old_detail = plan.note;
        if (plan.has_abs_target) {
            const std::string abs =
                "target_abs=" + detail::format_ea_upper(plan.abs_target);
            old_detail = old_detail.empty() ? abs : abs + "; " + old_detail;
        }
        if (in_.target_index == nullptr) {
            rec.note = old_detail.empty() ? std::string("-") : old_detail;
        } else {
            rec.note = format_target_note(plan, old_detail);
        }
        result_.indirect.push_back(rec);
    }

    // Task5: one record per recognized indirect tail-jump site (EA order).
    // Unrecognized forms (indexed switch tables, prefixed, non-32-bit) have
    // no record, so an override cannot name them as a branch site.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op != Op::Jmp || insn.branch == BranchKind::Direct) {
            continue;
        }
        if (!site_is_reachable(insn.ea)) continue;
        const IndirectTailJumpPlan plan =
            i < tail_jump_plans_.size() ? tail_jump_plans_[i]
                                        : IndirectTailJumpPlan{};
        if (!plan.recognized) continue;
        IndirectCallRecord rec;
        rec.call_ea = insn.ea;
        rec.target_ea = plan.target_ea;
        rec.has_abs_target = plan.has_abs_slot;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.target_kind = plan.target_kind;
        rec.ecx = plan.ecx;
        rec.edx = plan.edx;
        rec.eax = plan.eax;
        rec.ebx = plan.ebx;
        rec.esi = plan.esi;
        rec.edi = plan.edi;
        rec.stack_args = plan.stack_args;
        rec.status = plan.status;
        rec.reason = plan.reason;
        rec.note = plan.note.empty() ? plan.detail : plan.note;
        rec.target_resolution = plan.target_resolution;
        rec.abi_source = plan.abi_source;
        rec.resolved_ea = plan.resolved_ea;
        result_.indirect_jumps.push_back(rec);
    }

    result_.incompatible.erase(
        std::remove_if(result_.incompatible.begin(),
                       result_.incompatible.end(),
                       [&](const IncompatibleCall& rec) {
                           return !site_is_reachable(rec.site_ea);
                       }),
        result_.incompatible.end());

    EmitResult result;
    result.spots = std::move(result_.spots);
    result.direct_call_evidence = std::move(result_.direct_call_evidence);
    result.status = result.spots.empty() ? EmitStatus::EmittedAuto
                                         : EmitStatus::EmittedLocalManual;
    result.decoded_insns = insns_.size();
    std::size_t primary = 0;
    for (const InsnState& state : states_) {
        if (state.primary_manual) ++primary;
    }
    result.lowered_insns = insns_.size() - primary;
    if (in_.facts != nullptr && in_.facts->no_ret) {
        result.notes.push_back("no_ret");
    }
    if (in_.facts != nullptr && in_.facts->ret_imm_conflict) {
        result.notes.push_back("ret_imm_conflict");
    }
    if (!in_.extent_complete) result.notes.push_back("extent_incomplete");
    if (note_fallthrough_) result.notes.push_back("fallthrough_return");
    // Lowering-side notes (e.g. seh_handler_reachable) live in result_ and
    // must be merged into the final EmitResult before the sort/dedup.
    for (const std::string& note : result_.notes) {
        result.notes.push_back(note);
    }
    std::sort(result.notes.begin(), result.notes.end());
    result.notes.erase(std::unique(result.notes.begin(), result.notes.end()),
                       result.notes.end());

    std::string text;
    if (opt_.comments) {
        text += comment_safe(header_comment(result.status));
    }
    text += signature_ + "\n{\n";
    if (frame_usage.uses_frame || uses_dyn_alloca_16_) {
        // Decide the host-buffer branch from the same size source emit_body
        // used for a frame image, so a body `rt::frame_base()` anchor is
        // always replaced when the image is a host frame_buf.
        const std::uint64_t frame_image_bytes =
            frame_total_bytes_ > frame_bytes_ ? frame_total_bytes_
                                              : frame_bytes_;
        const bool host_frame_image =
            frame_buffer_mode_ ? frame_image_bytes <= kMaxFrameBytes
                               : frame_usage.frame_bytes <= kMaxFrameBytes;
        if (!uses_dyn_alloca_16_ && host_frame_image) {
            const u32 buf_bytes =
                frame_buffer_mode_ ? frame_bytes_ : frame_usage.frame_bytes;
            const std::string buf_lit = hex_compact(buf_bytes);
            if (!frame_buffer_mode_) {
                text += kIndent + "alignas(16) std::uint8_t frame_buf[" +
                        buf_lit + "] = {};\n";
            }
            const std::string kFrameBase = "rt::frame_base()";
            const std::string replacement =
                "rt::addr32(frame_buf + " + buf_lit + ")";
            std::size_t pos = 0;
            while ((pos = body.find(kFrameBase, pos)) != std::string::npos) {
                body.replace(pos, kFrameBase.size(), replacement);
                pos += replacement.size();
            }
        } else if (uses_dyn_alloca_16_ && frame_buffer_mode_ &&
                   std_stack_anchors_active()) {
            // One guest frame storage for the fixed frame image and the
            // dynamic alloca region: FrameScope(D) tops at EBP and
            // frame_buf_ptr(D) points at [EBP-D, EBP). Keep the original
            // zeroing semantics: a frame image that used to be a host
            // frame_buf[D] = {} is zeroed; a function whose fixed locals
            // previously lived in a non-zeroed FrameScope stays uninitialized.
            const u32 buf_bytes = static_cast<u32>(frame_bytes_);
            text += kIndent + "rt::FrameScope frame_scope(" +
                    detail::format_u32_literal(buf_bytes) + ");\n";
            text += kIndent + "std::uint8_t* const frame_buf = " +
                    (legacy_frame_buffer_mode_
                         ? std::string("rt::frame_buf_ptr(")
                         : std::string("rt::frame_buf_ptr_uninit(")) +
                    detail::format_u32_literal(buf_bytes) + ");\n";
            text += kIndent + "std::uint32_t dyn_esp = 0;\n";
        } else if (!uses_dyn_alloca_16_ && frame_buffer_mode_) {
            // Large non-dyn frame image: emit_body already declared the single
            // FrameScope(D) + frame_buf. A remaining frame_base() anchor in
            // the body is valid (FrameScope keeps EBP == frame_base()).
        } else {
            text += kIndent + "rt::FrameScope frame_scope(" +
                    detail::format_u32_literal(frame_usage.frame_bytes) + ");\n";
            if (uses_dyn_alloca_16_) {
                text += kIndent + "std::uint32_t dyn_esp = 0;\n";
            }
        }
    }
    text += body;
    text += "}\n\n";
    result.definition = std::move(text);
    result.imports = std::move(result_.imports);
    result.incompatible = std::move(result_.incompatible);
    result.indirect = std::move(result_.indirect);
    result.indirect_jumps = std::move(result_.indirect_jumps);
    result.override_errors = std::move(result_.override_errors);
    result.fatal_errors = std::move(result_.fatal_errors);
    result.target_worklist_failed = target_worklist_failed_;
    return result;
}


}  // namespace lower_detail

EmitResult lower_function(const EmitInput& input, const EmitOptions& options) {
    lower_detail::Lowerer lowerer(input, options);
    return lowerer.run();
}

}  // namespace age::engine::codegen::emit
