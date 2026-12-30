#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

std::string Lowerer::header_comment(EmitStatus status) const {
    std::string text;
    text += "// " + detail::format_ea_upper(in_.entry_ea) + " " +
            (in_.symbol.empty() ? std::string("-") : std::string(in_.symbol)) +
            " kind=" +
            (in_.kind.empty() ? std::string("-") : std::string(in_.kind)) +
            "\n";
    text += "// status=";
    text += emit_status_name(status);
    text += " abi=";
    if (have_abi_) {
        text += abi_->manual ? "manual" : "auto";
    } else {
        text += "none";
    }
    text += " params=";
    const std::string params = render_parameters(have_abi_ ? abi_ : nullptr);
    text += params.empty() ? std::string("none") : params;
    if (have_abi_) {
        text += " cleanup=";
        if (abi_->cleanup == abi::CleanupOwner::Callee) {
            text += "Callee";
        } else if (abi_->cleanup == abi::CleanupOwner::Caller) {
            text += "Caller";
        } else {
            text += "Unknown";
        }
        text += " ret_imm=" + std::to_string(abi_->ret_imm_bytes);
        text += " return_unconfirmed=";
        text += abi_->return_unconfirmed ? "true" : "false";
    }
    text += "\n";
    return text;
}

abi::ReturnKind Lowerer::caller_return_kind() const {
    if (!have_abi_ || abi_ == nullptr) return abi::ReturnKind::Unknown;
    return abi_->return_kind;
}

void Lowerer::emit_return_value(std::string& code, bool placeholder) const {
    const abi::ReturnKind kind = effective_return_kind(caller_return_kind());
    code += kIndent;
    if (placeholder) {
        if (kind == abi::ReturnKind::Void) {
            code += "return;\n";
        } else if (kind == abi::ReturnKind::Double) {
            code += "return 0.0;\n";
        } else {
            code += "return 0x00000000u;\n";
        }
        return;
    }
    switch (kind) {
        case abi::ReturnKind::U64:
            code += "return (static_cast<std::uint64_t>(edx) << 32) | "
                    "static_cast<std::uint32_t>(eax);\n";
            break;
        case abi::ReturnKind::Void:
            code += "return;\n";
            break;
        case abi::ReturnKind::Double:
            if (cur_x87_depth_ >= 1 &&
                cur_x87_depth_ <= x87_declared_depth_ && x87_has_lowered_) {
                code += "return fp" +
                        std::to_string(cur_x87_depth_ - 1) + ";\n";
            } else {
                code += "return 0.0;\n";
            }
            break;
        case abi::ReturnKind::U32:
        case abi::ReturnKind::Unknown:
        default:
            code += "return eax;\n";
            break;
    }
}

abi::ReturnKind Lowerer::group_abi_return_kind(guest_ea target_ea) const {
    if (in_.index == nullptr) return abi::ReturnKind::Unknown;
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), target_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != target_ea || it->label_only ||
        it->abi == nullptr) {
        return abi::ReturnKind::Unknown;
    }
    return it->abi->return_kind;
}

abi::ReturnKind Lowerer::resolved_target_return_kind(
    const TargetResolutionInfo& info) const {
    if (info.resolution == TargetResolution::Import) {
        return abi::ReturnKind::U32;
    }
    if (info.resolution == TargetResolution::GroupFunction) {
        return group_abi_return_kind(info.resolved_ea);
    }
    return abi::ReturnKind::Unknown;
}

abi::ReturnKind Lowerer::call_return_kind(std::size_t index) const {
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call) return abi::ReturnKind::Unknown;
    if (insn.branch == BranchKind::Direct) {
        if (!insn.branch_target) return abi::ReturnKind::Unknown;
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Import) return abi::ReturnKind::U32;
        if (target.kind == TargetKind::Typed && target.abi != nullptr) {
            return target.abi->return_kind;
        }
        return abi::ReturnKind::Unknown;
    }
    if (index < indirect_plans_.size() && indirect_plans_[index].valid) {
        return indirect_plans_[index].return_kind;
    }
    return abi::ReturnKind::Unknown;
}

bool Lowerer::group_abi_st0(guest_ea target_ea) const {
    if (in_.index == nullptr) return false;
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), target_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != target_ea || it->label_only ||
        it->abi == nullptr) {
        return false;
    }
    return resolution_st0_inputs(*it->abi) != 0;
}

u8 Lowerer::call_st0_input(std::size_t index) const {
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call) return 0u;
    if (insn.branch == BranchKind::Direct) {
        if (!insn.branch_target) return 0u;
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr) {
            return resolution_st0_inputs(*target.abi);
        }
        return 0u;
    }
    return 0u;
}

EmitResult Lowerer::make_whole(Reason reason, std::string detail,
                               std::size_t decoded) {
    EmitResult result;
    result.status = EmitStatus::ManualFunction;
    result.whole_reason = reason;
    result.detail = std::move(detail);
    result.decoded_insns = decoded;
    result.lowered_insns = 0;
    std::string text;
    if (opt_.comments) {
        text += comment_safe(header_comment(EmitStatus::ManualFunction));
    }
    text += signature_ + "\n{\n";
    text += "    // " + comment_safe("WHOLE_MANUAL: " +
                                    std::string(reason_name(reason))) +
            "\n";
    text += "    // " + comment_safe("MANUAL @" + detail::format_ea_upper(in_.entry_ea) +
                                    " -: " + reason_name(reason)) +
            "\n";
    emit_manual_trap(text, in_.entry_ea, "whole_function", reason);
    if (have_abi_ && abi_ != nullptr &&
        abi_->return_kind == abi::ReturnKind::Void) {
        text += "    return;\n";
    } else {
        text += "    return {};\n";
    }
    text += "}\n\n";
    result.definition = std::move(text);
    return result;
}

bool Lowerer::frame_recognized() const {
    if (in_.facts == nullptr || !in_.facts->frame_recognized) return false;
    return in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
           in_.facts->frame == abi::BodyFrameKind::EhEbp;
}

bool Lowerer::fuzzy_sp_aligned() const {
    return in_.facts != nullptr && in_.facts->fuzzy_sp_aligned &&
           fuzzy_sp_matched_;
}

bool Lowerer::is_abi_param_reg(u8 reg) const {
    if (!have_abi_) return false;
    switch (reg) {
        case 0: return abi_->eax;
        case 1: return abi_->ecx;
        case 2: return abi_->edx;
        case 3: return abi_->ebx;
        case 6: return abi_->esi;
        case 7: return abi_->edi;
        default: return false;
    }
}

bool Lowerer::find_stack_param(u32 offset, u32* width_bits) const {
    if (!have_abi_) return false;
    u32 width = 0;
    bool found = false;
    for (const abi::BodyStackArg& arg : abi_->stack_params) {
        if (arg.stack_off == offset) {
            width = std::max(width, arg.width_bits == 0 ? 32u : arg.width_bits);
            found = true;
        }
    }
    for (const u32 candidate : abi_->stack_offsets) {
        if (candidate == offset) {
            width = std::max(width, 32u);
            found = true;
        }
    }
    if (in_.facts != nullptr) {
        for (const abi::BodyStackArg& arg : in_.facts->stack_args) {
            if (arg.stack_off == offset) {
                width = std::max(width, arg.width_bits);
                found = true;
            }
        }
    }
    if (!found) return false;
    *width_bits = width == 0 ? 32u : width;
    return true;
}

// The ABI resolution's own declaration only (no body-facts fallback). The
// frameless [esp+disp] entry-slot mapping must never invent an argN that the
// emitted signature (e.g. a manual 0-stack group) does not declare.
bool Lowerer::find_declared_stack_param(u32 offset, u32* width_bits) const {
    if (!have_abi_ || abi_ == nullptr) return false;
    u32 width = 0;
    bool found = false;
    // Mirror render.cpp's signature_params(): when stack_params is non-empty
    // it is the complete parameter list; stack_offsets is only the fallback
    // for resolutions that carry no per-slot parameters.
    if (!abi_->stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            if (arg.stack_off == offset) {
                width = std::max(width,
                                 arg.width_bits == 0 ? 32u : arg.width_bits);
                found = true;
            }
        }
    } else {
        for (const u32 candidate : abi_->stack_offsets) {
            if (candidate == offset) {
                width = std::max(width, 32u);
                found = true;
            }
        }
    }
    if (!found) return false;
    *width_bits = width == 0 ? 32u : width;
    return true;
}

bool Lowerer::find_stack_param_covering(u32 relative, u32* arg_off,
                                        u32* width_bits,
                                        bool* width_unconfirmed,
                                        u8* byte_offset) const {
    if (!have_abi_ || abi_ == nullptr) return false;
    // Prefer declared ABI params first so raw 32-bit stack_offsets or
    // facts->stack_args cannot split a confirmed 64-bit param into its high
    // dword (which would emit an undeclared argN+1 name).
    if (find_declared_stack_param_covering(relative, arg_off, width_bits,
                                           width_unconfirmed, byte_offset)) {
        return true;
    }
    bool found = false;
    u32 best_off = 0;
    u32 best_width = 0;
    bool best_unconfirmed = false;
    const auto consider = [&](u32 off, u32 raw_width, bool unconfirmed) {
        const u32 w = raw_width == 0 ? 32u : raw_width;
        const u32 span = w > 32u ? 8u : 4u;
        if (relative < off) return;
        const u32 delta = relative - off;
        if (delta >= span) return;
        if (!found || off > best_off) {
            found = true;
            best_off = off;
            best_width = w;
            best_unconfirmed = unconfirmed;
        } else if (off == best_off) {
            best_width = std::max(best_width, w);
            best_unconfirmed = best_unconfirmed || unconfirmed;
        }
    };
    for (const abi::BodyStackArg& arg : abi_->stack_params) {
        consider(arg.stack_off, arg.width_bits, arg.width_unconfirmed);
    }
    for (const u32 candidate : abi_->stack_offsets) {
        consider(candidate, 32u, false);
    }
    if (in_.facts != nullptr) {
        for (const abi::BodyStackArg& arg : in_.facts->stack_args) {
            consider(arg.stack_off, arg.width_bits, arg.width_unconfirmed);
        }
    }
    if (!found) return false;
    *arg_off = best_off;
    *width_bits = best_width == 0 ? 32u : best_width;
    *width_unconfirmed = best_unconfirmed;
    *byte_offset = static_cast<u8>(relative - best_off);
    return true;
}

bool Lowerer::find_declared_stack_param_covering(u32 relative, u32* arg_off,
                                                 u32* width_bits,
                                                 bool* width_unconfirmed,
                                                 u8* byte_offset) const {
    if (!have_abi_ || abi_ == nullptr) return false;
    bool found = false;
    u32 best_off = 0;
    u32 best_width = 0;
    bool best_unconfirmed = false;
    const auto consider = [&](u32 off, u32 raw_width, bool unconfirmed) {
        const u32 w = raw_width == 0 ? 32u : raw_width;
        const u32 span = w > 32u ? 8u : 4u;
        if (relative < off) return;
        const u32 delta = relative - off;
        if (delta >= span) return;
        if (!found || off > best_off) {
            found = true;
            best_off = off;
            best_width = w;
            best_unconfirmed = unconfirmed;
        } else if (off == best_off) {
            best_width = std::max(best_width, w);
            best_unconfirmed = best_unconfirmed || unconfirmed;
        }
    };
    if (!abi_->stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            consider(arg.stack_off, arg.width_bits, arg.width_unconfirmed);
        }
    } else {
        for (const u32 candidate : abi_->stack_offsets) {
            consider(candidate, 32u, false);
        }
    }
    if (!found) return false;
    *arg_off = best_off;
    *width_bits = best_width == 0 ? 32u : best_width;
    *width_unconfirmed = best_unconfirmed;
    *byte_offset = static_cast<u8>(relative - best_off);
    return true;
}

bool Lowerer::classify_stack_arg_lea(const MemOperand& mem, u32* stack_off,
                                     u8* byte_offset) const {
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          (mem.base.index == 5 ||
           (fuzzy_sp_aligned() && mem.base.index == 3)))) {
        return false;
    }
    if (mem.has_index || !frame_recognized()) return false;
    if (mem.disp < 8) return false;
    if (mem.disp > std::numeric_limits<std::int32_t>::max()) return false;
    const u64 relative = static_cast<u64>(mem.disp - 8);
    if (relative > 0x7fffffffull) return false;
    u32 arg_off = 0;
    u8 arg_width = 32;
    u8 shift_bits = 0;
    if (!find_x87_stack_arg(static_cast<u32>(relative), 8, &arg_off,
                            &arg_width, &shift_bits)) {
        return false;
    }
    if (shift_bits % 8u != 0) return false;
    *stack_off = arg_off;
    *byte_offset = static_cast<u8>(shift_bits / 8u);
    return true;
}

const PromotedLocalSlot* Lowerer::find_promoted_local(
    std::int32_t disp, u8 width, u32* shift_bits) const {
    const std::int32_t bytes = static_cast<std::int32_t>(width / 8u);
    for (const PromotedLocalSlot& slot : promoted_locals_) {
        if (disp < slot.start) continue;
        if (disp + bytes > slot.start + static_cast<std::int32_t>(slot.span)) {
            continue;
        }
        if (shift_bits != nullptr) {
            *shift_bits =
                static_cast<u32>(disp - slot.start) * 8u;
        }
        return &slot;
    }
    return nullptr;
}

std::string Lowerer::promoted_local_read(const PromotedLocalSlot& slot,
                                         u32 shift_bits, u8 width) const {
    if (width == 64) {
        if (slot.bits == 64 && shift_bits == 0) return slot.name;
        return "(static_cast<std::uint64_t>(" + slot.name + ") >> " +
               detail::format_u32_literal(shift_bits) + ")";
    }
    if (slot.bits == 32 && width == 32 && shift_bits == 0) {
        return slot.name;
    }
    std::string expr = slot.name;
    if (shift_bits != 0) {
        expr = "(" + expr + " >> " + detail::format_u32_literal(shift_bits) + ")";
    }
    return "(static_cast<std::uint32_t>(" + expr + ") & " +
           detail::format_u32_literal(width_mask(width)) + ")";
}

std::string Lowerer::promoted_local_write(const PromotedLocalSlot& slot,
                                          u32 shift_bits, u8 width,
                                          const std::string& value) const {
    if (slot.bits == 64) {
        if (width == 64 && shift_bits == 0) {
            return slot.name + " = static_cast<std::uint64_t>(" + value +
                   ")";
        }
        const u64 mask = width >= 64 ? ~u64{0}
                                     : ((u64{1} << width) - u64{1});
        const u64 keep = ~(mask << shift_bits);
        std::string rhs;
        if (shift_bits == 0) {
            rhs = "(" + value + " & " + hex_u64(mask) + ")";
        } else {
            rhs = "(static_cast<std::uint64_t>(" + value + " & " +
                  hex_u64(mask) + ") << " + detail::format_u32_literal(shift_bits) + ")";
        }
        return slot.name + " = (" + slot.name + " & " + hex_u64(keep) +
               ") | " + rhs;
    }
    if (slot.bits == 32 && width == 32 && shift_bits == 0) {
        return slot.name + " = " + value;
    }
    if (width == slot.bits && shift_bits == 0) {
        return slot.name + " = static_cast<std::uint" +
               std::to_string(static_cast<unsigned>(slot.bits)) + "_t>(" +
               value + ")";
    }
    const u32 mask = width_mask(width);
    const u32 keep = ~(mask << shift_bits);
    std::string rhs;
    if (shift_bits == 0) {
        rhs = "(" + value + " & " + detail::format_u32_literal(mask) + ")";
    } else {
        rhs = "((" + value + " & " + detail::format_u32_literal(mask) + ") << " +
              detail::format_u32_literal(shift_bits) + ")";
    }
    return slot.name + " = (" + slot.name + " & " + detail::format_u32_literal(keep) + ") | " +
           rhs;
}

// P: conservative upper bound of the EBP-relative frame depth reserved by
// structural stack instructions across the whole function.  Only positive
// allocations are accumulated (push, sub esp,+N, add esp,-N); pops and
// add esp,+N are ignored so a low-address early-return pop cannot shrink the
// depth seen by a higher-address branch.  For the __SEH_prolog4 shape the
// helper itself reserves S + 0x20 bytes below EBP, where S is the first
// `push imm` argument; subsequent structural adjustments are still counted.
void Lowerer::compute_frame_depth() {
    prologue_frame_depth_ = 0;
    if (!frame_recognized()) return;
    std::size_t start = entry_index_;
    std::int64_t depth = 0;
    std::uint64_t max_depth = 0;
    if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp &&
        is_eh_prolog3_entry(insns_, entry_index_)) {
        // __EH_prolog3* (helper-only EBP setup) leaves ESP at
        // EBP - (S + 0x1C): S for the `sub esp, eax` frame argument and the
        // helper's fixed saved slots. The entry instructions are not counted
        // again; scan starts after the helper call.
        const std::uint64_t s = static_cast<std::uint64_t>(
            static_cast<std::uint32_t>(
                insns_[entry_index_].operands[0].imm));
        depth = static_cast<std::int64_t>(s + 0x1Cu);
        max_depth = static_cast<std::uint64_t>(depth);
        start = entry_index_ + 3;
    } else if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp &&
        is_seh_prolog4_entry(insns_, entry_index_)) {
        // __SEH_prolog4 (helper-only EBP setup) leaves ESP at
        // EBP - (S + 0x20): S for the `sub esp, eax` frame argument and the
        // helper's fixed saved slots.  The entry push S / push handler / call
        // are not counted again; scan starts after the helper call.
        const std::uint64_t s = static_cast<std::uint64_t>(
            static_cast<std::uint32_t>(
                insns_[entry_index_].operands[0].imm));
        depth = static_cast<std::int64_t>(s + 0x20u);
        max_depth = static_cast<std::uint64_t>(depth);
        start = entry_index_ + 3;
    } else if (fuzzy_sp_aligned() && fuzzy_sp_ebp_setup_idx_ != kNpos) {
        start = fuzzy_sp_ebp_setup_idx_ + 1;
    } else {
        // Skip the `mov ebp, esp` that installs EBP (and the preceding
        // push ebp).
        for (std::size_t i = entry_index_;
             i < insns_.size() && i < entry_index_ + 4; ++i) {
            if (is_mov_ebp_esp(insns_[i])) {
                start = i + 1;
                break;
            }
        }
    }
    for (std::size_t i = start; i < insns_.size(); ++i) {
        if (i >= states_.size() || !states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        if (is_sub_add_esp_imm(insn)) {
            const std::int64_t delta = esp_imm_delta(insn);
            if (delta > 0) depth += delta;
        } else if (insn.op == Op::Push) {
            const u8 bits =
                insn.stack_width_bits == 0 ? 32 : insn.stack_width_bits;
            depth += static_cast<std::int64_t>(bits / 8u);
        }
        if (static_cast<std::uint64_t>(depth) > max_depth) {
            max_depth = static_cast<std::uint64_t>(depth);
        }
    }
    prologue_frame_depth_ = max_depth;
}

static bool is_gs_cookie_xor_ebp(const std::vector<DecodedInsn>& insns,
                                 std::size_t idx) {
    const DecodedInsn& insn = insns[idx];
    if (insn.op != Op::Xor || insn.operand_count != 2) return false;
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Reg) {
        return false;
    }
    if (dst.reg.cls != RegClass::Gpr32 || src.reg.cls != RegClass::Gpr32) {
        return false;
    }
    if (src.reg.index != 5 || dst.reg.index == 5 || dst.reg.index == 4) {
        return false;
    }
    const u8 reg_idx = dst.reg.index;
    const auto is_same_reg32 = [reg_idx](const Operand& op) {
        return op.kind == OperandKind::Reg &&
               op.reg.cls == RegClass::Gpr32 && op.reg.index == reg_idx;
    };
    const auto is_ebp_local_mem = [](const Operand& op) {
        if (op.kind != OperandKind::Mem || op.mem.address_width_bits != 32) {
            return false;
        }
        return op.mem.has_base && op.mem.base.cls == RegClass::Gpr32 &&
               op.mem.base.index == 5 && !op.mem.has_index &&
               op.mem.disp < 0;
    };
    const auto is_abs_mem = [](const Operand& op) {
        if (op.kind != OperandKind::Mem || op.mem.address_width_bits != 32) {
            return false;
        }
        return !op.mem.has_base && !op.mem.has_index;
    };

    // Prologue: mov r32, [abs] ; xor r32, ebp ; mov [ebp-off], r32
    bool has_cookie_load = false;
    for (std::size_t k = 1; k <= 4 && k <= idx; ++k) {
        const DecodedInsn& prev = insns[idx - k];
        if (prev.op == Op::Mov && prev.operand_count == 2 &&
            is_same_reg32(prev.operands[0]) && is_abs_mem(prev.operands[1])) {
            has_cookie_load = true;
            break;
        }
    }
    bool has_cookie_store = false;
    for (std::size_t k = 1; k <= 4 && idx + k < insns.size(); ++k) {
        const DecodedInsn& next = insns[idx + k];
        if (next.op == Op::Mov && next.operand_count == 2 &&
            is_ebp_local_mem(next.operands[0]) &&
            is_same_reg32(next.operands[1])) {
            has_cookie_store = true;
            break;
        }
    }
    if (has_cookie_load && has_cookie_store) return true;

    // Epilogue: mov r32, [ebp-off] ; ... ; xor r32, ebp ; ... ; call/jmp
    bool has_local_load = false;
    for (std::size_t k = 1; k <= 8 && k <= idx; ++k) {
        const DecodedInsn& prev = insns[idx - k];
        if (prev.op == Op::Mov && prev.operand_count == 2 &&
            is_same_reg32(prev.operands[0]) &&
            is_ebp_local_mem(prev.operands[1])) {
            has_local_load = true;
            break;
        }
    }
    bool has_check_call = false;
    for (std::size_t k = 1; k <= 8 && idx + k < insns.size(); ++k) {
        const DecodedInsn& next = insns[idx + k];
        if (next.op == Op::Call || next.op == Op::Jmp) {
            has_check_call = true;
            break;
        }
    }
    return has_local_load && has_check_call;
}

bool Lowerer::block_local_push_slot_write(std::size_t index,
                                          const Operand& operand,
                                          u8 shape_width) const {
    if (index >= insns_.size() || operand.kind != OperandKind::Mem) {
        return false;
    }
    const MemOperand& mem = operand.mem;
    if (shape_width == 0 || (shape_width % 8u) != 0) return false;
    const std::int64_t bytes = static_cast<std::int64_t>(shape_width / 8u);
    if (mem.disp < 0 || (mem.disp % 4) != 0) return false;
    const std::size_t block_idx = block_of_insn(index);
    if (block_idx == kNpos || block_idx >= blocks_.size()) return false;
    const std::size_t begin = blocks_[block_idx].begin;
    std::int64_t depth_bytes = 0;
    for (std::size_t j = index; j-- > begin;) {
        if (j < states_.size() && states_[j].structural) return false;
        const DecodedInsn& prev = insns_[j];
        if (is_lea_esp_esp(prev)) continue;
        if (prev.op == Op::Push) {
            if (prev.operand_width_bits != 32 ||
                (prev.stack_width_bits != 0 && prev.stack_width_bits != 32) ||
                prev.operand_count != 1 || prev.lock || prev.rep != 0 ||
                prev.seg_override != SegOverride::None) {
                return false;
            }
            const Operand& src = prev.operands[0];
            if (src.kind == OperandKind::Reg) {
                if (src.reg.cls != RegClass::Gpr32 || src.reg.index == 4) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                if (src.width_bits != 32 || src.mem.address_width_bits != 32) {
                    return false;
                }
                const bool base_esp =
                    src.mem.has_base && src.mem.base.cls == RegClass::Gpr32 &&
                    src.mem.base.index == 4;
                const bool index_esp =
                    src.mem.has_index && src.mem.index.cls == RegClass::Gpr32 &&
                    src.mem.index.index == 4;
                if (base_esp || index_esp) return false;
            } else if (src.kind == OperandKind::Imm) {
                if (src.width_bits != 32 && src.width_bits != 8) {
                    return false;
                }
            } else {
                return false;
            }
            depth_bytes += 4;
            if (depth_bytes >= bytes && mem.disp <= depth_bytes - bytes) {
                return true;
            }
            continue;
        }
        if (prev.flow != FlowClass::None ||
            is_unmodeled_stack_effect(prev) ||
            ((prev.gpr_read_mask | prev.gpr_write_mask) & gpr_bit(4)) != 0) {
            return false;
        }
    }
    return false;
}

void Lowerer::plan_frame_usage() {
    promoted_locals_.clear();
    frame_buffer_mode_ = false;
    legacy_frame_buffer_mode_ = false;
    frame_access_extent_ = 0;
    frame_bytes_ = 0;
    frame_arg_base_ = 0;
    frame_total_bytes_ = 0;
    fuzzy_sp_arg_buf_off_.clear();
    if (!frame_recognized()) return;

    const bool std_anchors = std_stack_anchors_active();
    bool clean = true;
    bool feasible = true;
    bool has_indexed_frame_access = false;
    bool esp_anchor_read = false;
    std::vector<std::pair<std::int32_t, std::uint32_t>> intervals;
    std::vector<std::int32_t> lea_offsets;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        if (is_lea_esp_esp(insn)) continue;  // stack-neutral alignment NOP
        if (is_seh_handler_stub_establisher_frame_load(i)) continue;
        if (is_gs_cookie_xor_ebp(insns_, i)) continue;
        const X87Desc* x87 = find_x87_desc(insn.mnemonic);
        for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
            const Operand& operand = insn.operands[op_index];
            if (operand.kind == OperandKind::Reg) {
                u8 parent = 0;
                u8 width = 0;
                u8 shift = 0;
                if (gpr_parent(operand.reg, &parent, &width, &shift) &&
                    parent == 5) {
                    clean = false;  // bare EBP value read
                } else if (gpr_parent(operand.reg, &parent, &width, &shift) &&
                           parent == 4 && std_anchors &&
                           (width == 32 || width == 16)) {
                    std::int64_t esp_delta = 0;
                    if (std_esp_relation_known(i, &esp_delta)) {
                        // A relation-known ESP value read is a legal anchor
                        // materialization, but promoted C++ scalars would
                        // alias-split against the frame storage.
                        // The existing dyn_esp / EspSlot mov bridges keep
                        // their own value expression and are not new anchor
                        // reads.
                        const bool bridged =
                            dyn_esp_read_insns_.count(i) != 0 ||
                            esp_slot_by_mov_.count(i) != 0;
                        if (!bridged) esp_anchor_read = true;
                    }
                }
                continue;
            }
            if (operand.kind != OperandKind::Mem) continue;
            const MemOperand& mem = operand.mem;
            if (mem.address_width_bits != 32) {
                clean = false;
                feasible = false;
                continue;
            }
            const bool base_ebp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == 5;
            const bool base_esp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == 4;
            const bool base_ebx =
                fuzzy_sp_aligned() && mem.has_base &&
                mem.base.cls == RegClass::Gpr32 && mem.base.index == 3;
            const bool index_ebp =
                mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == 5;
            const bool index_esp =
                mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == 4;
            const bool index_ebx =
                fuzzy_sp_aligned() && mem.has_index &&
                mem.index.cls == RegClass::Gpr32 && mem.index.index == 3;
            if (std_anchors && base_esp) {
                clean = false;  // legacy clean/promotion proxy
                if (index_esp || index_ebp) {
                    feasible = false;
                    continue;
                }
                if (is_fsgs_segment(insn.seg_override) ||
                    is_fsgs_segment(mem.segment)) {
                    feasible = false;
                    continue;
                }
                std::int32_t ndisp = 0;
                const bool relation_known =
                    std_esp_mem_to_ebp(i, mem, &ndisp);
                if (mem.has_index) {
                    if (!relation_known) {
                        feasible = false;
                        continue;
                    }
                    MemOperand nm = mem;
                    nm.base = Reg{RegClass::Gpr32, 5};
                    nm.disp = ndisp;
                    const u8 width =
                        operand.width_bits == 0 ? 32u : operand.width_bits;
                    const bool width64_allowed =
                        x87 != nullptr || is_mmx_instruction(insn);
                    if (is_indexed_frame_form(insn, nm, width,
                                              width64_allowed)) {
                        has_indexed_frame_access = true;
                    } else {
                        feasible = false;
                    }
                    continue;
                }
                if (!relation_known) {
                    // No static EBP coordinate: only the existing
                    // pending/reserve/alias shape bridges may claim it. Any
                    // other clobbered or dynamic ESP access vetoes the frame
                    // image so the old fail-closed path is preserved.
                    // A clobbered/unknown or pre-frame anchor must not use a
                    // write-shape to keep feasible=true; only the dynamic
                    // alloca anchor (dyn_esp with a known delta) keeps the
                    // pending-shape bridge.
                    const StackRelation rel =
                        i < stack_rel_before_.size()
                            ? stack_rel_before_[i]
                            : StackRelation{};
                    if (rel.anchor != 3) {
                        u8 local_shape_width = 0;
                        if (rel.anchor == 0 &&
                            esp_relative_pending_write_shape(
                                insn, operand, &local_shape_width) &&
                            block_local_push_slot_write(i, operand,
                                                        local_shape_width)) {
                            continue;
                        }
                        feasible = false;
                        continue;
                    }
                    u8 shape_width = 0;
                    std::size_t owner = kNpos;
                    std::int64_t push_bytes = 0;
                    std::size_t low_slot = 0;
                    u8 lanes = 0;
                    u8 reserve_width = 0;
                    std::int64_t low_depth = 0;
                    u8 alias_lanes = 0;
                    u8 alias_width = 0;
                    const bool shape =
                        reserve_pending_slot_info(
                            insn, operand, &owner, &push_bytes, &low_slot,
                            &lanes, &reserve_width) ||
                        esp_relative_pending_write_shape(
                            insn, operand, &shape_width) ||
                        esp_pending_alias_info(insn, operand, &low_depth,
                                               &alias_lanes, &alias_width);
                    if (!shape) feasible = false;
                    continue;
                }
                // Relation-known fixed [esp+disp] normalizes to the same EBP
                // coordinate as [ebp+disp]. Pending/reserve bridges still
                // take precedence when lowering; an operand matching the
                // pending argument-write shape is deferred to those bridges
                // (never admitted as a frame slot on shape evidence alone).
                {
                    u8 pending_shape_width = 0;
                    std::size_t pending_owner = kNpos;
                    std::int64_t pending_push_bytes = 0;
                    std::size_t pending_low_slot = 0;
                    u8 pending_lanes = 0;
                    u8 pending_reserve_width = 0;
                    if (reserve_pending_slot_info(
                            insn, operand, &pending_owner,
                            &pending_push_bytes, &pending_low_slot,
                            &pending_lanes, &pending_reserve_width) ||
                        esp_relative_pending_write_shape(
                            insn, operand, &pending_shape_width)) {
                        continue;
                    }
                }
                if (ndisp < 0) {
                    const std::uint64_t depth =
                        static_cast<std::uint64_t>(
                            -static_cast<std::int64_t>(ndisp));
                    if (depth > frame_access_extent_) {
                        frame_access_extent_ = depth;
                    }
                    if (insn.op == Op::Lea) {
                        lea_offsets.push_back(ndisp);
                        continue;
                    }
                    if (insn.op == Op::Call || insn.op == Op::Jmp) {
                        feasible = false;
                        continue;
                    }
                    const u8 width =
                        operand.width_bits == 0 ? 32u : operand.width_bits;
                    if (width != 8 && width != 16 && width != 32 &&
                        width != 64) {
                        feasible = false;
                        continue;
                    }
                    if (width == 64 && x87 == nullptr &&
                        !is_mmx_instruction(insn)) {
                        feasible = false;
                        continue;
                    }
                    const u32 bytes = width / 8u;
                    if (static_cast<std::int64_t>(ndisp) +
                            static_cast<std::int64_t>(bytes) >
                        0) {
                        feasible = false;
                        continue;
                    }
                    intervals.emplace_back(ndisp, bytes);
                    continue;
                }
                if (insn.op == Op::Call || insn.op == Op::Jmp) {
                    feasible = false;
                }
                // coord >= 0: declared argument region or the [ebp+0..7]
                // gap; lowering classifies it or fails closed. No frame
                // extent contribution.
                continue;
            }
            if (base_esp || index_esp) clean = false;
            if (index_ebp) clean = false;
            if (index_esp || index_ebp) feasible = false;
            if (index_ebx || (base_ebx && (mem.has_index || mem.disp < 8))) {
                clean = false;
            }
            if (base_ebx) continue;
            if (base_ebp && mem.has_index) {
                const u8 width =
                    operand.width_bits == 0 ? 32u : operand.width_bits;
                const bool width64_allowed =
                    x87 != nullptr || is_mmx_instruction(insn);
                if (is_indexed_frame_form(insn, mem, width,
                                          width64_allowed)) {
                    has_indexed_frame_access = true;
                    continue;
                }
                clean = false;
                feasible = false;
                continue;
            }
            if (!(base_ebp && !mem.has_index && mem.disp < 0)) continue;
            if (mem.disp < std::numeric_limits<std::int32_t>::min()) {
                clean = false;
                feasible = false;
                continue;
            }
            // A counts every fixed [ebp-d] operand (LEA, direct access, x87
            // memory), including instructions that later fail lower closed.
            const std::uint64_t depth =
                static_cast<std::uint64_t>(-mem.disp);
            if (depth > frame_access_extent_) frame_access_extent_ = depth;
            // A fixed [ebp-d] LEA is address-taken, not a memory access.
            // It selects the whole-function frame_buf mode below.
            if (insn.op == Op::Lea) {
                lea_offsets.push_back(
                    static_cast<std::int32_t>(mem.disp));
                continue;
            }
            if (insn.op == Op::Call || insn.op == Op::Jmp) {
                clean = false;
                const bool plain_indirect_call =
                    insn.op == Op::Call &&
                    insn.branch == BranchKind::IndirectMem &&
                    insn.operand_count == 1 && operand.width_bits == 32 &&
                    (mem.segment == SegOverride::None ||
                     mem.segment == SegOverride::Ss) &&
                    insn.seg_override == SegOverride::None;
                if (!plain_indirect_call) {
                    feasible = false;
                }
            }
            const u8 width =
                operand.width_bits == 0 ? 32u : operand.width_bits;
            if (width != 8 && width != 16 && width != 32 && width != 64) {
                clean = false;
                feasible = false;
                continue;
            }
            if (width == 64 && x87 == nullptr && !is_mmx_instruction(insn)) {
                clean = false;  // only x87 f64 and MMX m64 locals use 64-bit
                feasible = false;
            }
            const u32 bytes = width / 8u;
            if (mem.disp + bytes > 0) {
                clean = false;
                feasible = false;
            }
            intervals.emplace_back(static_cast<std::int32_t>(mem.disp),
                                   bytes);
        }
    }

    const std::uint64_t extent =
        std::max<std::uint64_t>(prologue_frame_depth_,
                                frame_access_extent_);
    frame_bytes_ = (extent + 15u) & ~std::uint64_t{15};

    const bool legacy_frame_ok =
        clean && frame_bytes_ > 0 &&
        (!lea_offsets.empty() || has_indexed_frame_access);
    legacy_frame_buffer_mode_ = legacy_frame_ok;
    const bool frame_ok = std_anchors ? feasible : clean;
    if (frame_ok && frame_bytes_ > 0 &&
        (!lea_offsets.empty() || has_indexed_frame_access)) {
        // Any fixed [ebp-d] LEA puts the whole function on one contiguous
        // guest frame image: all [ebp-d] accesses (direct, x87, LEA) use
        // frame_buf, never promoted C++ scalars or FrameScope.  A clean
        // function with only dynamically indexed [ebp+idx*scale+disp]
        // accesses uses the same buffer and runtime-checked offsets.
        frame_buffer_mode_ = true;
        frame_arg_base_ = frame_bytes_;
        frame_total_bytes_ = frame_bytes_;
        if (fuzzy_sp_aligned()) {
            std::map<u32, u8> addr_taken_args;
            for (std::size_t i = 0; i < insns_.size(); ++i) {
                if (states_[i].structural) continue;
                const DecodedInsn& insn = insns_[i];
                if (insn.op != Op::Lea) continue;
                for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                    const Operand& operand = insn.operands[oi];
                    if (operand.kind != OperandKind::Mem) continue;
                    const MemOperand& mem = operand.mem;
                    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
                        mem.base.index != 3 || mem.has_index ||
                        mem.disp < 8) {
                        continue;
                    }
                    u32 stack_off = 0;
                    u8 byte_offset = 0;
                    if (classify_stack_arg_lea(mem, &stack_off, &byte_offset)) {
                        u32 decl_width = 32;
                        if (!find_declared_stack_param(stack_off,
                                                       &decl_width)) {
                            continue;
                        }
                        const u8 slot_bits = decl_width > 32 ? 64u : 32u;
                        auto& entry = addr_taken_args[stack_off];
                        if (slot_bits > entry) entry = slot_bits;
                    }
                }
            }
            if (!addr_taken_args.empty()) {
                std::uint64_t next_off = frame_arg_base_;
                for (const auto& [stack_off, slot_bits] : addr_taken_args) {
                    const std::uint64_t bytes = slot_bits / 8u;
                    if (bytes == 8u) {
                        next_off = (next_off + 7u) & ~std::uint64_t{7};
                    }
                    fuzzy_sp_arg_buf_off_[stack_off] =
                        FuzzyArgBufSlot{static_cast<u32>(next_off), slot_bits};
                    next_off += bytes;
                }
                frame_total_bytes_ = (next_off + 15u) & ~std::uint64_t{15};
                if (frame_total_bytes_ > kMaxFrameBytes) {
                    fuzzy_sp_arg_buf_off_.clear();
                    frame_total_bytes_ = frame_bytes_;
                }
            }
        }
        return;
    }

    const bool promotion_ok =
        std_anchors ? (clean && !esp_anchor_read) : clean;
    if (promotion_ok && (!intervals.empty() || !lea_offsets.empty())) {
        const std::vector<std::pair<std::int32_t, std::uint32_t>>
            direct_intervals = intervals;
        for (const std::int32_t offset : lea_offsets) {
            intervals.emplace_back(offset, 1u);
        }
        std::sort(intervals.begin(), intervals.end());
        std::vector<PromotedLocalSlot> slots;
        bool ok = true;
        for (std::size_t k = 0; k < intervals.size();) {
            const std::int32_t start = intervals[k].first;
            std::int64_t end =
                static_cast<std::int64_t>(start) + intervals[k].second;
            std::size_t j = k + 1;
            while (j < intervals.size() &&
                   static_cast<std::int64_t>(intervals[j].first) < end) {
                end = std::max<std::int64_t>(
                    end, static_cast<std::int64_t>(intervals[j].first) +
                             intervals[j].second);
                ++j;
            }
            const std::int64_t span = end - start;
            if (span <= 0 || span > 8 || end > 0) {
                ok = false;
                break;
            }
            PromotedLocalSlot slot;
            slot.start = start;
            slot.span = static_cast<std::uint32_t>(span);
            slot.bits = span <= 1 ? 8
                       : span <= 2 ? 16
                       : span <= 4 ? 32
                                   : 64;
            slot.name = local_slot_name(start);
            slots.push_back(std::move(slot));
            k = j;
        }
        if (ok) {
            // A slot that exists only because its address is taken gets a
            // pointer-width (4-byte) backing store when the adjacent frame
            // bytes allow it. Directly accessed slots keep their exact span.
            for (std::size_t si = 0; si < slots.size(); ++si) {
                PromotedLocalSlot& slot = slots[si];
                bool direct = false;
                for (const auto& interval : direct_intervals) {
                    const std::int64_t a = interval.first;
                    const std::int64_t b = a + interval.second;
                    if (a < static_cast<std::int64_t>(slot.start) +
                                slot.span &&
                        b > slot.start) {
                        direct = true;
                        break;
                    }
                }
                if (direct || slot.span >= 4) continue;
                std::int64_t limit = 0;
                if (si + 1 < slots.size()) {
                    limit = std::min<std::int64_t>(limit, slots[si + 1].start);
                }
                const std::int64_t widened = std::min<std::int64_t>(
                    static_cast<std::int64_t>(slot.start) + 4, limit);
                if (widened >
                    static_cast<std::int64_t>(slot.start) + slot.span) {
                    slot.span =
                        static_cast<std::uint32_t>(widened - slot.start);
                    slot.bits = slot.span <= 1 ? 8
                              : slot.span <= 2 ? 16
                              : slot.span <= 4 ? 32
                                               : 64;
                }
            }
            promoted_locals_ = std::move(slots);
        }
    }
}

// Map a fixed [ebp-d] (disp<0) to its byte offset in frame_buf.  Valid only
// in frame_buf mode.  width_bits == 0 is a pointer-only (LEA) access; other
// widths must fit below EBP (width <= d) so the access never crosses the top
// of the buffer.  d is computed in uint64_t so -INT32_MIN is representable.
std::optional<u32> Lowerer::frame_buffer_offset(std::int32_t disp,
                                                u8 width_bits) const {
    if (!frame_buffer_mode_ || disp >= 0) return std::nullopt;
    const std::uint64_t d =
        static_cast<std::uint64_t>(-static_cast<std::int64_t>(disp));
    if (d == 0 || d > frame_bytes_) return std::nullopt;
    if (width_bits != 0) {
        const std::uint64_t width =
            static_cast<std::uint64_t>(width_bits / 8u);
        if (width == 0 || width > d) return std::nullopt;
        const std::uint64_t off = frame_bytes_ - d;
        if (off > frame_bytes_ || width > frame_bytes_ - off) {
            return std::nullopt;
        }
    }
    return static_cast<u32>(frame_bytes_ - d);
}

// A legal dynamically indexed EBP frame form: [ebp + index*scale + disp]
// with a 32-bit non-ESP/non-EBP index, a negative int32 displacement and no
// FS/GS segment override.  Indexed LEA uses the same form with a pointer-only
// width-0 offset; indirect control-flow targets and non-x87/non-MMX 64-bit
// widths stay fail-closed.
bool Lowerer::is_indexed_frame_form(const DecodedInsn& insn,
                                    const MemOperand& mem, u8 width_bits,
                                    bool width64_allowed) const {
    if (insn.op == Op::Call || insn.op == Op::Jmp) {
        return false;
    }
    if (mem.address_width_bits != 32) return false;
    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != 5) {
        return false;
    }
    if (!mem.has_index || mem.index.cls != RegClass::Gpr32 ||
        mem.index.index >= 8) {
        return false;
    }
    const u8 index = mem.index.index;
    if (index == 4 || index == 5) return false;
    if (is_fsgs_segment(insn.seg_override) ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if (mem.disp >= 0 ||
        mem.disp < std::numeric_limits<std::int32_t>::min()) {
        return false;
    }
    if (width_bits != 8 && width_bits != 16 && width_bits != 32 &&
        width_bits != 64) {
        return false;
    }
    if (width_bits == 64 && !width64_allowed) return false;
    const u32 scale = mem.scale == 0 ? 1 : mem.scale;
    if (scale != 1 && scale != 2 && scale != 4 && scale != 8) return false;
    return true;
}

std::string Lowerer::frame_indexed_offset_expr(u8 index_reg,
                                               std::int32_t disp, u32 scale,
                                               u8 width_bits) const {
    return "rt::frame_indexed_offset(" +
           detail::format_u32_literal(static_cast<u32>(frame_bytes_)) + ", " +
           detail::value_gpr32_name(index_reg) + ", " +
           "static_cast<std::int32_t>(" +
           detail::format_u32_literal(static_cast<u32>(disp)) + "), " +
           detail::format_u32_literal(scale) + ", " +
           detail::format_u32_literal(static_cast<u32>(width_bits / 8u)) + ")";
}

std::size_t Lowerer::block_for_start(guest_ea ea) const {
    const auto found = block_by_start_.find(ea);
    if (found == block_by_start_.end()) return kNpos;
    return found->second;
}

std::size_t Lowerer::next_contiguous(std::size_t index) const {
    if (index + 1 >= insns_.size()) return kNpos;
    if (insns_[index + 1].ea !=
        static_cast<guest_ea>(insns_[index].ea + insns_[index].length)) {
        return kNpos;
    }
    return index + 1;
}

std::size_t Lowerer::block_of_insn(std::size_t index) const {
    if (index >= insn_block_.size()) return kNpos;
    return insn_block_[index];
}

// An MSVC C++ EH funclet ends with `mov eax, <state>; jmp ___CxxFrameHandler3`.
// The jump target is the runtime's handler dispatcher, not a guest function:
// emit a structured trap for the handler state instead of running the generic
// tail-call gate (which turns every funclet into an incompatible call). Only
// the exact MSVC shape in an unreachable block is recognized; everything else
// stays on the fail-closed tail-call path.
bool Lowerer::is_cxx_frame_handler3_funclet_tail_shape(
    std::size_t index) const {
    if (index >= insns_.size()) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Jmp || insn.branch != BranchKind::Direct ||
        !insn.branch_target || *insn.branch_target != kCxxFrameHandler3Ea ||
        insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    if (block_for_start(*insn.branch_target) != kNpos) return false;
    const std::size_t block = block_of_insn(index);
    if (block == kNpos) return false;
    if (!pending_.empty()) return false;
    if (index == 0) return false;
    const DecodedInsn& prev = insns_[index - 1];
    if (prev.ea + prev.length != insn.ea ||
        block_of_insn(index - 1) != block) {
        return false;
    }
    if (prev.op != Op::Mov || prev.operand_count != 2 || prev.lock ||
        prev.rep != 0 || prev.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = prev.operands[0];
    const Operand& src = prev.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Eax) ||
        dst.width_bits != 32 || !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Imm || src.width_bits != 32 ||
        src.imm_width_bits != 32 || src.imm == 0 || (src.imm & 3u) != 0) {
        return false;
    }
    return true;
}

bool Lowerer::is_cxx_frame_handler3_funclet_tail(std::size_t index) const {
    if (!is_cxx_frame_handler3_funclet_tail_shape(index)) return false;
    const std::size_t block = block_of_insn(index);
    return block != kNpos && !blocks_[block].reachable;
}

// The entry of an unreachable MSVC C++ EH funclet reads the establisher frame
// from [esp+8] (`mov edx, dword ptr [esp + 8]`). The whole block is dead code
// that ends in the structured ___CxxFrameHandler3 trap, so lower that load to a
// defined zero instead of a fail-closed EspRelative manual spot. Anything else
// (reachable entry, missing/wrong tail, extra prefixes, different addressing)
// stays on the generic memory path and keeps reporting EspRelative.
bool Lowerer::is_seh_handler_stub_establisher_frame_load(
    std::size_t index) const {
    if (index >= insns_.size()) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Edx) ||
        dst.width_bits != 32 || !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32) return false;
    const MemOperand& mem = src.mem;
    if (!mem.has_base || mem.has_index ||
        mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != static_cast<u8>(Gpr32::Esp) ||
        !mem.has_disp || mem.disp != 8 || mem.address_width_bits != 32 ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || block >= blocks_.size()) return false;
    const Block& blk = blocks_[block];
    if (blk.reachable || blk.begin != index || blk.end <= blk.begin) {
        return false;
    }
    return is_cxx_frame_handler3_funclet_tail(blk.end - 1);
}

void Lowerer::mark_primary(guest_ea ea) {
    const auto found = index_by_ea_.find(ea);
    if (found == index_by_ea_.end()) return;
    states_[found->second].primary_manual = true;
}

void Lowerer::add_spot(guest_ea ea, u8 length, const std::string& mnemonic,
                       Reason reason, const std::string& detail,
                       const std::string& op_class, const std::string& form,
                       const std::string& action) {
    ManualSpot spot;
    spot.ea = ea;
    spot.length = length;
    spot.mnemonic = mnemonic;
    spot.reason = reason;
    spot.detail = detail;
    spot.op_class = op_class;
    spot.form = form;
    spot.action = action;
    result_.spots.push_back(std::move(spot));
}

bool Lowerer::decode_ranges() {
    if (in_.hull.empty()) {
        result_.detail = "empty hull";
        return false;
    }
    if (in_.ranges.empty()) {
        result_.detail = "no ranges";
        return false;
    }
    hull_base_ = in_.hull_base_ea == 0 ? in_.entry_ea : in_.hull_base_ea;
    const guest_ea hull_end =
        hull_base_ + static_cast<guest_ea>(in_.hull.size());
    intervals_.clear();
    for (const abi::CodeRange& range : in_.ranges) {
        if (range.end <= range.begin || range.begin < hull_base_ ||
            range.end > hull_end) {
            result_.detail = "range outside supplied hull";
            return false;
        }
        intervals_.push_back(Interval{range.begin, range.end});
    }
    std::sort(intervals_.begin(), intervals_.end(),
              [](const Interval& a, const Interval& b) {
                  return a.begin < b.begin ||
                         (a.begin == b.begin && a.end < b.end);
              });
    std::vector<Interval> merged;
    for (const Interval& interval : intervals_) {
        if (!merged.empty() && interval.begin < merged.back().end) {
            if (interval.end > merged.back().end) {
                merged.back().end = interval.end;
            }
        } else {
            merged.push_back(interval);
        }
    }
    intervals_ = std::move(merged);

    insns_.clear();
    for (const Interval& interval : intervals_) {
        guest_ea ea = interval.begin;
        while (ea < interval.end) {
            const std::size_t offset = static_cast<std::size_t>(ea - hull_base_);
            const std::size_t available = std::min(
                static_cast<std::size_t>(interval.end - ea),
                in_.hull.size() - offset);
            if (available == 0) {
                result_.detail = "decode window empty at " + detail::format_ea_upper(ea);
                return false;
            }
            const DecodeResult decoded = decode_instruction(
                std::span<const u8>(in_.hull.data() + offset, available), ea);
            if (!decoded.ok() || decoded.insn->length == 0) {
                result_.detail = "decode failed at " + detail::format_ea_upper(ea);
                return false;
            }
            const u8 length = decoded.insn->length;
            insns_.push_back(*decoded.insn);
            ea = static_cast<guest_ea>(ea + length);
        }
    }
    std::sort(insns_.begin(), insns_.end(),
              [](const DecodedInsn& a, const DecodedInsn& b) {
                  return a.ea < b.ea;
              });
    index_by_ea_.clear();
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        index_by_ea_[insns_[i].ea] = i;
    }
    const auto entry = index_by_ea_.find(in_.entry_ea);
    if (entry == index_by_ea_.end()) {
        result_.detail = "no decoded instruction starts at the entry";
        return false;
    }
    entry_index_ = entry->second;
    return true;
}

void Lowerer::analyze_switch_jumps() {
    switch_plans_.assign(insns_.size(), SwitchJumpPlan{});
    if (in_.switch_tables.empty()) return;
    std::map<guest_ea, std::size_t> site_counts;
    for (const SwitchTableFact& fact : in_.switch_tables) {
        ++site_counts[fact.site_ea];
    }
    for (const SwitchTableFact& fact : in_.switch_tables) {
        if (site_counts[fact.site_ea] != 1) continue;
        if (fact.shape != SwitchShape::DirectDword &&
            fact.shape != SwitchShape::ByteMappedDword) {
            continue;
        }
        const auto site_it = index_by_ea_.find(fact.site_ea);
        if (site_it == index_by_ea_.end()) continue;
        const std::size_t site_index = site_it->second;
        if (site_index >= insns_.size()) continue;
        const DecodedInsn& insn = insns_[site_index];
        if (insn.op != Op::Jmp || insn.flow != FlowClass::Jump ||
            insn.branch != BranchKind::IndirectMem ||
            insn.operand_count != 1 || insn.legacy_prefix_count != 0 ||
            insn.rep != 0 || insn.lock ||
            insn.seg_override != SegOverride::None ||
            insn.operand_size_override || insn.address_size_override ||
            insn.has_other_prefix ||
            insn.encoding != InstructionEncoding::Legacy ||
            insn.address_width_bits != 32) {
            continue;
        }
        const Operand& operand = insn.operands[0];
        if (operand.kind != OperandKind::Mem || operand.width_bits != 32) {
            continue;
        }
        const MemOperand& mem = operand.mem;
        if (mem.address_width_bits != 32 || mem.has_base ||
            !mem.has_index || mem.index.cls != RegClass::Gpr32 ||
            mem.index.index != fact.index_reg ||
            !is_value_gpr_index(fact.index_reg) ||
            (mem.scale == 0 ? 1 : mem.scale) != 4 || !mem.has_disp ||
            mem.disp < 0 ||
            mem.disp > static_cast<std::int64_t>(0xFFFFFFFFull) ||
            static_cast<guest_ea>(mem.disp) != fact.table_ea) {
            continue;
        }
        if (mem.segment == SegOverride::Fs ||
            mem.segment == SegOverride::Gs || fact.cases.empty()) {
            continue;
        }
        std::set<u32> seen_indices;
        bool ok = true;
        for (const SwitchCaseFact& row : fact.cases) {
            if (!seen_indices.insert(row.index).second) {
                ok = false;
                break;
            }
            if (index_by_ea_.find(row.target_ea) == index_by_ea_.end()) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;
        SwitchJumpPlan plan;
        plan.valid = true;
        plan.default_ea = fact.default_ea;
        plan.index_reg = fact.index_reg;
        plan.shape = fact.shape;
        plan.cases = fact.cases;
        switch_plans_[site_index] = std::move(plan);
    }
}

bool Lowerer::build_blocks() {
    std::vector<bool> leader(insns_.size(), false);
    if (!insns_.empty()) leader[0] = true;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (i == 0) {
            leader[i] = true;
        } else if (insns_[i - 1].ea + insns_[i - 1].length !=
                   insns_[i].ea) {
            leader[i] = true;
        }
        const DecodedInsn& insn = insns_[i];
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            insn.branch == BranchKind::Direct && insn.branch_target) {
            const auto target = index_by_ea_.find(*insn.branch_target);
            if (target != index_by_ea_.end()) leader[target->second] = true;
        }
        if (insn.flow == FlowClass::Jump ||
            insn.flow == FlowClass::Conditional ||
            insn.flow == FlowClass::Return ||
            insn.flow == FlowClass::Trap) {
            const guest_ea next_ea =
                static_cast<guest_ea>(insn.ea + insn.length);
            const auto next = index_by_ea_.find(next_ea);
            if (next != index_by_ea_.end()) leader[next->second] = true;
        }
    }
    for (const SwitchJumpPlan& plan : switch_plans_) {
        if (!plan.valid) continue;
        for (const SwitchCaseFact& row : plan.cases) {
            const auto target = index_by_ea_.find(row.target_ea);
            if (target != index_by_ea_.end()) leader[target->second] = true;
        }
    }
    const auto entry_index = index_by_ea_.find(in_.entry_ea);
    if (entry_index == index_by_ea_.end()) {
        return false;
    }
    leader[entry_index->second] = true;

    blocks_.clear();
    insn_block_.assign(insns_.size(), kNpos);
    std::size_t begin = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (i != 0 && !leader[i]) continue;
        if (i != begin) {
            Block block;
            block.begin = begin;
            block.end = i;
            block.start = insns_[begin].ea;
            blocks_.push_back(block);
            for (std::size_t j = begin; j < i; ++j) {
                insn_block_[j] = blocks_.size() - 1;
            }
        }
        begin = i;
    }
    Block last;
    last.begin = begin;
    last.end = insns_.size();
    if (insns_.empty()) return false;
    last.start = insns_[begin].ea;
    blocks_.push_back(last);
    for (std::size_t j = begin; j < insns_.size(); ++j) {
        insn_block_[j] = blocks_.size() - 1;
    }

    block_by_start_.clear();
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        block_by_start_[blocks_[b].start] = b;
    }
    entry_block_ = block_for_start(in_.entry_ea);
    if (entry_block_ == kNpos) return false;

    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        Block& block = blocks_[b];
        const DecodedInsn& last_insn = insns_[block.end - 1];
        const auto add_succ = [&](std::size_t target) {
            if (target == kNpos) return;
            if (std::find(block.succ.begin(), block.succ.end(), target) ==
                block.succ.end()) {
                block.succ.push_back(target);
            }
        };
        switch (last_insn.flow) {
            case FlowClass::Jump:
                if (last_insn.branch == BranchKind::Direct &&
                    last_insn.branch_target) {
                    add_succ(block_for_start(*last_insn.branch_target));
                } else if (last_insn.branch == BranchKind::IndirectMem) {
                    const std::size_t last_index = block.end - 1;
                    if (last_index < switch_plans_.size() &&
                        switch_plans_[last_index].valid) {
                        for (const SwitchCaseFact& row :
                             switch_plans_[last_index].cases) {
                            add_succ(block_for_start(row.target_ea));
                        }
                    }
                }
                break;
            case FlowClass::Conditional:
                if (last_insn.branch == BranchKind::Direct &&
                    last_insn.branch_target) {
                    add_succ(block_for_start(*last_insn.branch_target));
                }
                if (block.end < insns_.size() &&
                    last_insn.ea + last_insn.length ==
                        insns_[block.end].ea) {
                    add_succ(block_of_insn(block.end));
                }
                break;
            case FlowClass::Return:
                break;
            case FlowClass::Trap:
                break;
            case FlowClass::None:
            case FlowClass::Call:
                if (block.end < insns_.size() &&
                    last_insn.ea + last_insn.length ==
                        insns_[block.end].ea) {
                    add_succ(block_of_insn(block.end));
                }
                break;
            case FlowClass::Unsupported:
                break;
        }
    }
    return true;
}

std::size_t Lowerer::fallthrough_block(std::size_t block_index) const {
    const Block& block = blocks_[block_index];
    if (block.end == 0) return kNpos;
    const DecodedInsn& last_insn = insns_[block.end - 1];
    if (block.end >= insns_.size()) return kNpos;
    if (last_insn.ea + last_insn.length != insns_[block.end].ea) return kNpos;
    return block_of_insn(block.end);
}

void Lowerer::compute_reachability() {
    for (Block& block : blocks_) block.reachable = false;
    block_preds_.assign(blocks_.size(), {});
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ < blocks_.size()) block_preds_[succ].push_back(b);
        }
    }
    if (entry_block_ == kNpos) return;
    std::vector<std::size_t> work;
    blocks_[entry_block_].reachable = true;
    work.push_back(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (const std::size_t succ : blocks_[b].succ) {
            if (blocks_[succ].reachable) continue;
            blocks_[succ].reachable = true;
            work.push_back(succ);
        }
    }
}

// A same-block out-argument reservation: `sub esp, N` followed (with no
// branch, readback or other stack update) by a write to each of its N/4
// 32-bit slots and then the consuming call. Pure local-frame `sub esp`
// allocations have no complete [esp+...] write set and stay fail-closed.
std::size_t Lowerer::classify_arg_reserve(std::size_t index) const {
    if (index >= insns_.size()) return 0;
    const DecodedInsn& sub = insns_[index];
    if (sub.op != Op::Sub || sub.operand_count != 2 || sub.lock ||
        sub.rep != 0 || sub.seg_override != SegOverride::None ||
        !is_gpr32_esp(sub.operands[0]) || sub.operands[0].width_bits != 32 ||
        sub.operands[1].kind != OperandKind::Imm) {
        return 0;
    }
    const std::int64_t raw = static_cast<std::int64_t>(
        static_cast<std::int32_t>(
            static_cast<std::uint32_t>(sub.operands[1].imm)));
    if (raw <= 0 || (raw % 4) != 0 || raw > 4 * 256) return 0;
    const std::size_t slots = static_cast<std::size_t>(raw / 4);
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || block >= blocks_.size() ||
        !blocks_[block].reachable) {
        return 0;
    }
    std::vector<bool> written(slots, false);
    bool found_call = false;
    std::int64_t stack_adj = 0;
    bool has_alias = false;
    u8 alias_reg = 0;
    std::int64_t alias_stack_adj = 0;
    std::size_t call_index = kNpos;
    auto is_mov_r32_esp = [](const DecodedInsn& insn, u8* out_reg) -> bool {
        if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
            insn.rep != 0 || insn.seg_override != SegOverride::None) {
            return false;
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
            dst.reg.index == 4) {
            return false;
        }
        if (src.kind != OperandKind::Reg || src.reg.cls != RegClass::Gpr32 ||
            src.reg.index != 4) {
            return false;
        }
        if (out_reg) *out_reg = dst.reg.index;
        return true;
    };
    for (std::size_t j = index + 1; j < blocks_[block].end; ++j) {
        const DecodedInsn& d = insns_[j];
        if (d.op == Op::Call) {
            if (has_alias) {
                for (u8 k = 0; k < d.operand_count; ++k) {
                    const Operand& op = d.operands[k];
                    if (op.kind == OperandKind::Reg &&
                        (op.reg.cls == RegClass::Gpr32 ||
                         op.reg.cls == RegClass::Gpr16 ||
                         op.reg.cls == RegClass::Gpr8) &&
                        op.reg.index == alias_reg) {
                        return 0;
                    }
                    if (op.kind == OperandKind::Mem &&
                        ((op.mem.has_base &&
                          op.mem.base.cls == RegClass::Gpr32 &&
                          op.mem.base.index == alias_reg) ||
                         (op.mem.has_index &&
                          op.mem.index.cls == RegClass::Gpr32 &&
                          op.mem.index.index == alias_reg))) {
                        return 0;
                    }
                }
                bool reg_param_used = (alias_reg == 1 || alias_reg == 2);
                if (d.branch == BranchKind::Direct && d.branch_target) {
                    const TargetInfo target = resolve_target(*d.branch_target);
                    if (target.kind == TargetKind::Typed &&
                        target.abi != nullptr) {
                        reg_param_used = (alias_reg == 1 && target.abi->ecx) ||
                                         (alias_reg == 2 && target.abi->edx);
                    }
                }
                if (reg_param_used) return 0;
            }
            call_index = j;
            found_call = true;
            break;
        }
        if (d.op == Op::Jmp || d.op == Op::Jcc || d.op == Op::Ret ||
            d.op == Op::Int3 || d.op == Op::Pop || d.op == Op::Leave ||
            is_unmodeled_stack_effect(d) || is_sub_add_esp_imm(d)) {
            return 0;
        }
        u8 mov_reg = 0;
        if (is_mov_r32_esp(d, &mov_reg)) {
            if (has_alias) return 0;
            has_alias = true;
            alias_reg = mov_reg;
            alias_stack_adj = stack_adj;
            continue;
        }
        if (has_alias && (d.gpr_write_mask & gpr_bit(alias_reg)) != 0) {
            return 0;
        }
        if (d.op == Op::Push) {
            if (d.lock || d.rep != 0 ||
                d.seg_override != SegOverride::None ||
                (d.stack_width_bits != 0 && d.stack_width_bits != 32) ||
                d.operand_width_bits != 32 || d.operand_count != 1) {
                return 0;
            }
            const Operand& src = d.operands[0];
            if (src.kind == OperandKind::Reg &&
                (src.reg.cls == RegClass::Gpr32 ||
                 src.reg.cls == RegClass::Gpr16) &&
                src.reg.index == 4) {
                return 0;
            }
            if (src.kind == OperandKind::Mem &&
                ((src.mem.has_base && src.mem.base.cls == RegClass::Gpr32 &&
                  src.mem.base.index == 4) ||
                 (src.mem.has_index &&
                  src.mem.index.cls == RegClass::Gpr32 &&
                  src.mem.index.index == 4))) {
                return 0;
            }
            if (has_alias) {
                if (src.kind == OperandKind::Reg &&
                    (src.reg.cls == RegClass::Gpr32 ||
                     src.reg.cls == RegClass::Gpr16) &&
                    src.reg.index == alias_reg) {
                    return 0;
                }
                if (src.kind == OperandKind::Mem &&
                    ((src.mem.has_base && src.mem.base.cls == RegClass::Gpr32 &&
                      src.mem.base.index == alias_reg) ||
                     (src.mem.has_index &&
                      src.mem.index.cls == RegClass::Gpr32 &&
                      src.mem.index.index == alias_reg))) {
                    return 0;
                }
            }
            stack_adj += 4;
            continue;
        }
        if ((d.gpr_write_mask & gpr_bit(4)) != 0) return 0;
        for (u8 k = 0; k < d.operand_count; ++k) {
            const Operand& op = d.operands[k];
            if (op.kind == OperandKind::Reg) {
                if ((op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16) &&
                    op.reg.index == 4) {
                    return 0;
                }
                if (has_alias &&
                    (op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16 ||
                     op.reg.cls == RegClass::Gpr8) &&
                    op.reg.index == alias_reg) {
                    return 0;
                }
                continue;
            }
            if (op.kind != OperandKind::Mem) continue;
            const MemOperand& mem = op.mem;
            const bool base_esp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == 4;
            const bool index_esp =
                mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == 4;
            const bool base_alias =
                has_alias && mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == alias_reg;
            const bool index_alias =
                has_alias && mem.has_index &&
                mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == alias_reg;
            if (!base_esp && !index_esp && !base_alias && !index_alias) continue;
            if (index_esp || index_alias || mem.has_index ||
                mem.address_width_bits != 32) {
                return 0;
            }
            if (d.seg_override != SegOverride::None ||
                is_fsgs_segment(mem.segment)) {
                return 0;
            }
            if (!op.write || op.read || d.lock || d.rep != 0) return 0;
            const bool x87_store =
                find_x87_desc(d.mnemonic) != nullptr;
            if (!(op.width_bits == 32 ||
                  (op.width_bits == 64 && x87_store))) {
                return 0;
            }
            if ((mem.disp % 4) != 0) return 0;
            const std::int64_t base_adj =
                base_alias ? alias_stack_adj : stack_adj;
            const std::int64_t relative = mem.disp - base_adj;
            if (relative < 0 || relative >= raw) return 0;
            if ((relative % 4) != 0) return 0;
            const std::size_t q =
                static_cast<std::size_t>(relative / 4);
            if (q >= slots) return 0;
            if (op.width_bits == 32) {
                written[q] = true;
            } else {
                if (q + 1 >= slots) return 0;
                written[q] = true;
                written[q + 1] = true;
            }
        }
    }
    if (!found_call) return 0;
    if (has_alias) {
        bool overwritten = false;
        for (std::size_t k = call_index + 1; k < blocks_[block].end; ++k) {
            const DecodedInsn& post = insns_[k];
            if ((post.gpr_read_mask & gpr_bit(alias_reg)) != 0) {
                return 0;
            }
            if ((post.gpr_write_mask & gpr_bit(alias_reg)) != 0) {
                overwritten = true;
                break;
            }
        }
        const bool caller_saved = (alias_reg == 0 || alias_reg == 1 || alias_reg == 2);
        if (!overwritten && !caller_saved) return 0;
    }
    for (const bool slot : written) {
        if (!slot) return 0;
    }
    return slots;
}

void Lowerer::structural_analysis() {
    states_.assign(insns_.size(), InsnState{});
    dynamic_frame_probe_ea_ = 0;
    uses_dyn_alloca_16_ = false;
    for (const DecodedInsn& insn : insns_) {
        if (insn.op != Op::Call && insn.op != Op::Jmp) continue;
        if (insn.branch != BranchKind::Direct || !insn.branch_target) {
            continue;
        }
        const guest_ea target = *insn.branch_target;
        if (target == kAllocaProbe8Ea) {
            dynamic_frame_probe_ea_ = insn.ea;
            break;
        }
        if (target == kAllocaProbe16Ea) {
            uses_dyn_alloca_16_ = true;
        }
    }
    const auto mark = [&](std::size_t index, bool clears_pending) {
        states_[index].structural = true;
        if (clears_pending) states_[index].clears_pending = true;
    };

    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (insns_[i].op == Op::Nop || is_self_mov_noop_insn(insns_[i]) ||
            is_self_lea_noop_insn(insns_[i])) {
            mark(i, false);
            states_[i].structural_noop = true;
        }
    }

    // MSVC C++ multiple-inheritance adjustor thunk prefix:
    //   sub/add ecx, imm; jmp loc_target
    // Follow the unconditional direct jump to the real prologue entry inside
    // this function; the thunk instructions themselves remain ordinary body
    // instructions.
    std::size_t prologue_entry = entry_index_;
    {
        std::size_t idx = entry_index_;
        std::size_t adj_count = 0;
        while (idx != kNpos && idx < insns_.size()) {
            const DecodedInsn& insn = insns_[idx];
            const bool is_ecx_adj =
                (insn.op == Op::Sub || insn.op == Op::Add) &&
                insn.operand_count == 2 && !insn.lock && insn.rep == 0 &&
                insn.seg_override == SegOverride::None &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[0].reg.cls == RegClass::Gpr32 &&
                insn.operands[0].reg.index == 1 &&
                insn.operands[1].kind == OperandKind::Imm;
            if (!is_ecx_adj) break;
            ++adj_count;
            idx = next_contiguous(idx);
        }
        if (adj_count > 0 && idx != kNpos && idx < insns_.size()) {
            const DecodedInsn& jmp = insns_[idx];
            if (jmp.op == Op::Jmp && jmp.flow == FlowClass::Jump &&
                jmp.branch == BranchKind::Direct &&
                jmp.branch_target.has_value() && !jmp.lock && jmp.rep == 0 &&
                jmp.seg_override == SegOverride::None) {
                const auto target_it = index_by_ea_.find(*jmp.branch_target);
                if (target_it != index_by_ea_.end() &&
                    !(target_it->second >= entry_index_ &&
                      target_it->second <= idx)) {
                    prologue_entry = target_it->second;
                }
            }
        }
    }

    // MSVC __SEH_prolog4 / __EH_prolog3* frame shapes. The helper (not this
    // function) performs the EBP frame setup, so the three-instruction entry
    // is the structural prologue; the matching epilogue helper call + ret[
    // imm] tail is structural too. [ebp-d] locals / frame_base() then work as
    // for EhEbp.
    bool helper_prologue_shape = false;
    if (frame_recognized() &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp) {
        if (is_eh_prolog3_entry(insns_, prologue_entry)) {
            helper_prologue_shape = true;
            mark(prologue_entry, false);
            mark(prologue_entry + 1, false);
            mark(prologue_entry + 2, true);
            for (std::size_t k = 0; k + 1 < insns_.size(); ++k) {
                if (is_eh_epilog3_tail(insns_, k)) mark(k, true);
            }
        } else if (is_seh_prolog4_entry(insns_, prologue_entry)) {
            helper_prologue_shape = true;
            mark(prologue_entry, false);
            mark(prologue_entry + 1, false);
            mark(prologue_entry + 2, true);
            for (std::size_t k = 0; k + 1 < insns_.size(); ++k) {
                if (is_seh_epilog4_tail(insns_, k)) mark(k, true);
            }
        }
    }

    // Narrow prologue/epilogue recognition, gated on the ABI frame kind.
    if (frame_recognized() && !helper_prologue_shape) {
        const abi::BodyFrameKind frame = in_.facts->frame;
        std::vector<std::size_t> candidate;
        std::set<u8> saved_regs;
        std::set<std::size_t> prologue_ecx;
        std::set<std::size_t> prologue_gs;
        std::set<std::size_t> prologue_gs_clear;
        bool gs_recognized = false;
        GsCookiePrologueShape gs_shape;
        std::vector<std::int32_t> gs_slots;
        bool has_seh_slot = false;
        std::int32_t seh_slot = 0;
        std::size_t i = prologue_entry;
        bool ok = true;
        // EhEbp only: the recognized prologue candidate owns an SEH or GS
        // cookie structural slot (SEH registration pushes / lea+fs:[0] pair /
        // GS cookie triple). The dummy-pop skip below requires this slot.
        bool eh_structural_slot = false;
        if (frame == abi::BodyFrameKind::StandardEbp) {
            std::size_t fuzzy_setup = kNpos;
            if (in_.facts != nullptr && in_.facts->fuzzy_sp_aligned &&
                match_fuzzy_sp_prologue(insns_, prologue_entry, &fuzzy_setup)) {
                fuzzy_sp_matched_ = true;
                fuzzy_sp_ebp_setup_idx_ = fuzzy_setup;
                for (std::size_t k = prologue_entry; k <= fuzzy_setup; ++k) {
                    candidate.push_back(k);
                }
                saved_regs.insert(3);
                i = next_contiguous(fuzzy_setup);
            } else {
                const DecodedInsn& first = insns_[i];
                if (first.op == Op::Mov && first.operand_count == 2 &&
                    first.operands[0].kind == OperandKind::Reg &&
                    first.operands[1].kind == OperandKind::Reg &&
                    first.operands[0].reg.cls == RegClass::Gpr32 &&
                    first.operands[1].reg.cls == RegClass::Gpr32 &&
                    first.operands[0].reg.index == 7 &&
                    first.operands[1].reg.index == 7) {
                    candidate.push_back(i);
                    const std::size_t next = next_contiguous(i);
                    if (next == kNpos) {
                        ok = false;
                    } else {
                        i = next;
                    }
                }
                if (ok) {
                    u8 reg = 0;
                    if (i < insns_.size() && is_push_reg(insns_[i], &reg) &&
                        reg == 5) {
                        candidate.push_back(i);
                        const std::size_t next = next_contiguous(i);
                        if (next != kNpos && is_mov_ebp_esp(insns_[next])) {
                            candidate.push_back(next);
                            i = next_contiguous(next);
                        } else {
                            ok = false;
                        }
                    } else {
                        ok = false;
                    }
                }
            }
            // PR (prologue push ecx): only the run immediately following
            // `mov ebp, esp` may be the StandardEbp local-slot allocation.
            // It is structural only with fail-closed evidence: (a) an
            // EBP-relative access overlapping [ebp - 4*k, ebp), (b) a
            // following callee-saved prologue push, or (c) leave / mov
            // esp,ebp in the function. Without evidence the push stays an
            // ordinary pending push. Once accepted, the loop continues so
            // the following push ebx/esi/edi enter prologue_saved.
            bool at_prologue_head = true;
            std::int64_t esp_depth = 0;
            const u8 kSaveMask = static_cast<u8>(
                gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
            // Registers visibly written inside the entry straight-line
            // segment. A later `push r` of a written register is an argument
            // push, not the function's entry-value save push.
            u8 prologue_written = 0;
            for (const std::size_t index : candidate) {
                if (states_[index].structural_noop) continue;
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (insns_[index].gpr_write_mask & kSaveMask));
            }
            while (ok && i != kNpos && i < insns_.size()) {
                if (at_prologue_head) {
                    u8 ecx_reg = 0;
                    if (is_push_reg(insns_[i], &ecx_reg) && ecx_reg == 1) {
                        std::vector<std::size_t> run;
                        std::size_t j = i;
                        while (j != kNpos && j < insns_.size() &&
                               is_push_reg(insns_[j], &ecx_reg) &&
                               ecx_reg == 1) {
                            run.push_back(j);
                            j = next_contiguous(j);
                        }
                        bool evidenced = false;
                        for (std::size_t r = 0;
                             r < insns_.size() && !evidenced; ++r) {
                            const DecodedInsn& insn = insns_[r];
                            for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                                if (operand_overlaps_leading_ecx_slots(
                                        insn.operands[oi], run.size())) {
                                    evidenced = true;
                                    break;
                                }
                            }
                        }
                        if (!evidenced && j < insns_.size()) {
                            u8 next_reg = 0;
                            if (is_push_reg(insns_[j], &next_reg) &&
                                (next_reg == 3 || next_reg == 6 ||
                                 next_reg == 7)) {
                                evidenced = true;
                            }
                        }
                        if (!evidenced) {
                            for (const DecodedInsn& insn : insns_) {
                                if (insn.op == Op::Leave ||
                                    is_mov_esp_ebp(insn)) {
                                    evidenced = true;
                                    break;
                                }
                            }
                        }
                        if (evidenced) {
                            for (const std::size_t index : run) {
                                candidate.push_back(index);
                                prologue_ecx.insert(index);
                            }
                            esp_depth +=
                                4 * static_cast<std::int64_t>(run.size());
                            i = j;
                            at_prologue_head = false;
                            continue;
                        }
                    }
                }
                at_prologue_head = false;
                // MSVC /GS prologue triple: mark it structural and keep
                // scanning so the following callee-saved pushes still enter
                // prologue_saved.
                if (!gs_recognized && i + 2 < insns_.size() &&
                    insns_[i].ea + insns_[i].length == insns_[i + 1].ea &&
                    insns_[i + 1].ea + insns_[i + 1].length ==
                        insns_[i + 2].ea) {
                    GsCookiePrologueShape shape;
                    if (match_gs_cookie_prologue_shape(
                            insns_[i], insns_[i + 1], insns_[i + 2],
                            &shape)) {
                        candidate.push_back(i);
                        candidate.push_back(i + 1);
                        candidate.push_back(i + 2);
                        prologue_gs.insert(i);
                        prologue_gs.insert(i + 1);
                        prologue_gs.insert(i + 2);
                        if (shape.push_form) {
                            shape.slot = static_cast<std::int32_t>(
                                -(esp_depth + 4));
                            prologue_gs_clear.insert(i + 2);
                            esp_depth += 4;
                        }
                        gs_shape = shape;
                        gs_recognized = true;
                        gs_slots.push_back(shape.slot);
                        for (std::size_t k = 0; k < 3; ++k) {
                            if (states_[i + k].structural_noop) continue;
                            prologue_written = static_cast<u8>(
                                prologue_written |
                                (insns_[i + k].gpr_write_mask & kSaveMask));
                        }
                        i = next_contiguous(i + 2);
                        continue;
                    }
                }
                if (is_sub_add_esp_imm(insns_[i])) {
                    esp_depth += esp_imm_delta(insns_[i]);
                    if (esp_depth < 0) esp_depth = 0;
                    candidate.push_back(i);
                    i = next_contiguous(i);
                    continue;
                }
                if (insns_[i].op == Op::Mov && insns_[i].operand_count == 2 &&
                    insns_[i].operands[0].kind == OperandKind::Reg &&
                    insns_[i].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[i].operands[0].reg.index == 0 &&
                    insns_[i].operands[1].kind == OperandKind::Imm) {
                    const std::uint32_t probe_bytes =
                        static_cast<std::uint32_t>(
                            insns_[i].operands[1].imm);
                    std::size_t scan = next_contiguous(i);
                    bool found_probe = false;
                    while (scan != kNpos && scan < insns_.size()) {
                        const DecodedInsn& s = insns_[scan];
                        if (s.op == Op::Call && s.branch == BranchKind::Direct &&
                            s.branch_target &&
                            *s.branch_target == kAllocaProbeEa) {
                            found_probe = true;
                            break;
                        }
                        u8 s_reg = 0;
                        if ((s.op == Op::Push && is_push_reg(s, &s_reg) &&
                             (s_reg == 3 || s_reg == 6 || s_reg == 7)) ||
                            is_sub_add_esp_imm(s)) {
                            scan = next_contiguous(scan);
                            continue;
                        }
                        break;
                    }
                    if (found_probe) {
                        esp_depth += static_cast<std::int64_t>(probe_bytes);
                        candidate.push_back(i);
                        std::size_t cur = next_contiguous(i);
                        while (cur != scan) {
                            u8 s_reg = 0;
                            if (insns_[cur].op == Op::Push &&
                                is_push_reg(insns_[cur], &s_reg) &&
                                (prologue_written & gpr_bit(s_reg)) == 0) {
                                esp_depth += 4;
                                saved_regs.insert(s_reg);
                                candidate.push_back(cur);
                            } else if (is_sub_add_esp_imm(insns_[cur])) {
                                esp_depth += esp_imm_delta(insns_[cur]);
                                if (esp_depth < 0) esp_depth = 0;
                                candidate.push_back(cur);
                            }
                            cur = next_contiguous(cur);
                        }
                        candidate.push_back(scan);
                        i = next_contiguous(scan);
                        continue;
                    }
                }
                u8 reg = 0;
                if (is_push_reg(insns_[i], &reg) &&
                    (reg == 3 || reg == 6 || reg == 7)) {
                    esp_depth += 4;
                    if ((prologue_written & gpr_bit(reg)) == 0) {
                        candidate.push_back(i);
                        saved_regs.insert(reg);
                    }
                    i = next_contiguous(i);
                    continue;
                }
                // Ordinary straight-line instructions (loads, moves,
                // arithmetic, ...) between the frame setup and the first
                // branch / call / stack instruction do not end the prologue
                // segment. Continue scanning to the first terminator while
                // tracking callee-saved writes and refusing any stack or
                // frame-pointer modification.
                const DecodedInsn& prologue_insn = insns_[i];
                if (prologue_insn.op == Op::Push ||
                    prologue_insn.op == Op::Pop ||
                    prologue_insn.op == Op::Leave ||
                    prologue_insn.op == Op::Ret ||
                    prologue_insn.op == Op::Unclassified ||
                    prologue_insn.flow != FlowClass::None ||
                    is_unmodeled_stack_effect(prologue_insn) ||
                    (prologue_insn.gpr_write_mask &
                     (gpr_bit(4) | gpr_bit(5))) != 0) {
                    break;
                }
                if (states_[i].structural_noop) {
                    i = next_contiguous(i);
                    continue;
                }
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (prologue_insn.gpr_write_mask & kSaveMask));
                i = next_contiguous(i);
                continue;
            }
        } else if (frame == abi::BodyFrameKind::EhEbp) {
            u8 reg = 0;
            if (i < insns_.size() && is_push_reg(insns_[i], &reg) &&
                reg == 5) {
                candidate.push_back(i);
                const std::size_t next = next_contiguous(i);
                if (next != kNpos && is_mov_ebp_esp(insns_[next])) {
                    candidate.push_back(next);
                    i = next_contiguous(next);
                } else {
                    ok = false;
                }
            } else {
                ok = false;
            }
            if (ok) {
                u64 minus_one = 0;
                u8 fs_reg = 0;
                if (i == kNpos || i + 3 >= insns_.size() ||
                    !is_push_imm(insns_[i], &minus_one) ||
                    minus_one != 0xFFFFFFFFull ||
                    !is_push_imm(insns_[i + 1], nullptr) ||
                    !is_fs0_read(insns_[i + 2]) ||
                    insns_[i + 2].operands[0].reg.index == 4 ||
                    insns_[i + 2].operands[0].reg.index == 5 ||
                    !is_push_reg(insns_[i + 3], &fs_reg) ||
                    fs_reg != insns_[i + 2].operands[0].reg.index) {
                    ok = false;
                } else {
                    for (std::size_t k = 0; k < 4; ++k) {
                        candidate.push_back(i + k);
                    }
                    // push -1; push handler; mov r,fs:[0]; push r
                    eh_structural_slot = true;
                    i = next_contiguous(i + 3);
                }
            }
            std::int64_t esp_depth = ok ? 12 : 0;
            const u8 kSaveMask = static_cast<u8>(
                gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
            u8 prologue_written = 0;
            for (const std::size_t index : candidate) {
                if (states_[index].structural_noop) continue;
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (insns_[index].gpr_write_mask & kSaveMask));
            }
            while (ok && i != kNpos && i < insns_.size()) {
                if (is_sub_add_esp_imm(insns_[i])) {
                    esp_depth += esp_imm_delta(insns_[i]);
                    if (esp_depth < 0) esp_depth = 0;
                    candidate.push_back(i);
                    i = next_contiguous(i);
                    continue;
                }
                if (insns_[i].op == Op::Mov && insns_[i].operand_count == 2 &&
                    insns_[i].operands[0].kind == OperandKind::Reg &&
                    insns_[i].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[i].operands[0].reg.index == 0 &&
                    insns_[i].operands[1].kind == OperandKind::Imm) {
                    const std::uint32_t probe_bytes =
                        static_cast<std::uint32_t>(
                            insns_[i].operands[1].imm);
                    std::size_t scan = next_contiguous(i);
                    bool found_probe = false;
                    while (scan != kNpos && scan < insns_.size()) {
                        const DecodedInsn& s = insns_[scan];
                        if (s.op == Op::Call && s.branch == BranchKind::Direct &&
                            s.branch_target &&
                            *s.branch_target == kAllocaProbeEa) {
                            found_probe = true;
                            break;
                        }
                        u8 s_reg = 0;
                        if ((s.op == Op::Push && is_push_reg(s, &s_reg) &&
                             (s_reg == 3 || s_reg == 6 || s_reg == 7)) ||
                            is_sub_add_esp_imm(s)) {
                            scan = next_contiguous(scan);
                            continue;
                        }
                        break;
                    }
                    if (found_probe) {
                        esp_depth += static_cast<std::int64_t>(probe_bytes);
                        candidate.push_back(i);
                        std::size_t cur = next_contiguous(i);
                        while (cur != scan) {
                            u8 s_reg = 0;
                            if (insns_[cur].op == Op::Push &&
                                is_push_reg(insns_[cur], &s_reg) &&
                                (prologue_written & gpr_bit(s_reg)) == 0) {
                                esp_depth += 4;
                                saved_regs.insert(s_reg);
                                candidate.push_back(cur);
                            } else if (is_sub_add_esp_imm(insns_[cur])) {
                                esp_depth += esp_imm_delta(insns_[cur]);
                                if (esp_depth < 0) esp_depth = 0;
                                candidate.push_back(cur);
                            }
                            cur = next_contiguous(cur);
                        }
                        candidate.push_back(scan);
                        i = next_contiguous(scan);
                        continue;
                    }
                }
                if (is_disp_below_zero(insns_[i])) {
                    const std::size_t next = next_contiguous(i);
                    u8 write_reg = 0;
                    if (next != kNpos &&
                        is_fs0_write(insns_[next], &write_reg) &&
                        write_reg == insns_[i].operands[0].reg.index) {
                        candidate.push_back(i);
                        candidate.push_back(next);
                        // SEH node registration slot: lea r,[ebp-neg]; mov
                        // fs:[0], r.
                        eh_structural_slot = true;
                        has_seh_slot = true;
                        seh_slot =
                            static_cast<std::int32_t>(
                                insns_[i].operands[1].mem.disp);
                        std::size_t after_seh = next_contiguous(next);
                        if (after_seh != kNpos && after_seh < insns_.size() &&
                            insns_[after_seh].op == Op::Mov &&
                            insns_[after_seh].operand_count == 2 &&
                            insns_[after_seh].operands[0].kind ==
                                OperandKind::Reg &&
                            insns_[after_seh].operands[0].reg.cls ==
                                RegClass::Gpr32 &&
                            insns_[after_seh].operands[0].reg.index == 0 &&
                            insns_[after_seh].operands[1].kind ==
                                OperandKind::Imm) {
                            const std::uint32_t probe_bytes =
                                static_cast<std::uint32_t>(
                                    insns_[after_seh].operands[1].imm);
                            std::size_t scan = next_contiguous(after_seh);
                            bool found_probe = false;
                            while (scan != kNpos && scan < insns_.size()) {
                                const DecodedInsn& s = insns_[scan];
                                if (s.op == Op::Call &&
                                    s.branch == BranchKind::Direct &&
                                    s.branch_target &&
                                    *s.branch_target == kAllocaProbeEa) {
                                    found_probe = true;
                                    break;
                                }
                                u8 s_reg = 0;
                                if ((s.op == Op::Push &&
                                     is_push_reg(s, &s_reg) &&
                                     (s_reg == 3 || s_reg == 6 ||
                                      s_reg == 7)) ||
                                    is_sub_add_esp_imm(s)) {
                                    scan = next_contiguous(scan);
                                    continue;
                                }
                                break;
                            }
                            if (found_probe) {
                                esp_depth +=
                                    static_cast<std::int64_t>(probe_bytes);
                                candidate.push_back(after_seh);
                                std::size_t cur = next_contiguous(after_seh);
                                while (cur != scan) {
                                    u8 s_reg = 0;
                                    if (insns_[cur].op == Op::Push &&
                                        is_push_reg(insns_[cur], &s_reg) &&
                                        (prologue_written & gpr_bit(s_reg)) ==
                                            0) {
                                        esp_depth += 4;
                                        saved_regs.insert(s_reg);
                                        candidate.push_back(cur);
                                    } else if (is_sub_add_esp_imm(
                                                   insns_[cur])) {
                                        esp_depth +=
                                            esp_imm_delta(insns_[cur]);
                                        if (esp_depth < 0) esp_depth = 0;
                                        candidate.push_back(cur);
                                    }
                                    cur = next_contiguous(cur);
                                }
                                candidate.push_back(scan);
                            }
                        }
                        break;
                    }
                    ok = false;
                    break;
                }
                if (is_push_reg(insns_[i], &reg) && reg != 4 && reg != 5) {
                    const bool is_save =
                        reg == 3 || reg == 6 || reg == 7;
                    if (!is_save ||
                        (prologue_written & gpr_bit(reg)) == 0) {
                        if (gs_recognized && !gs_shape.push_form &&
                            reg == gs_shape.reg && !is_save) {
                            const std::int32_t copy_slot =
                                static_cast<std::int32_t>(-(esp_depth + 4));
                            if (std::find(gs_slots.begin(), gs_slots.end(),
                                          copy_slot) == gs_slots.end()) {
                                gs_slots.push_back(copy_slot);
                            }
                        }
                        esp_depth += 4;
                        candidate.push_back(i);
                        if (is_save) saved_regs.insert(reg);
                    } else {
                        esp_depth += 4;
                    }
                    i = next_contiguous(i);
                    continue;
                }
                if (i + 2 < insns_.size()) {
                    GsCookiePrologueShape shape;
                    if (insns_[i].ea + insns_[i].length ==
                            insns_[i + 1].ea &&
                        insns_[i + 1].ea + insns_[i + 1].length ==
                            insns_[i + 2].ea &&
                        match_gs_cookie_prologue_shape(
                            insns_[i], insns_[i + 1], insns_[i + 2],
                            &shape)) {
                        candidate.push_back(i);
                        candidate.push_back(i + 1);
                        candidate.push_back(i + 2);
                        prologue_gs.insert(i);
                        prologue_gs.insert(i + 1);
                        prologue_gs.insert(i + 2);
                        if (shape.push_form) {
                            shape.slot = static_cast<std::int32_t>(
                                -(esp_depth + 4));
                            prologue_gs_clear.insert(i + 2);
                            esp_depth += 4;
                        }
                        gs_shape = shape;
                        gs_recognized = true;
                        gs_slots.push_back(shape.slot);
                        for (std::size_t k = 0; k < 3; ++k) {
                            if (states_[i + k].structural_noop) continue;
                            prologue_written = static_cast<u8>(
                                prologue_written |
                                (insns_[i + k].gpr_write_mask & kSaveMask));
                        }
                        // GS cookie / saved-slot structural triple.
                        eh_structural_slot = true;
                        i = next_contiguous(i + 2);
                        continue;
                    }
                }
                const DecodedInsn& prologue_insn = insns_[i];
                if (prologue_insn.op == Op::Push ||
                    prologue_insn.op == Op::Pop ||
                    prologue_insn.op == Op::Leave ||
                    prologue_insn.op == Op::Ret ||
                    prologue_insn.op == Op::Unclassified ||
                    prologue_insn.flow != FlowClass::None ||
                    is_unmodeled_stack_effect(prologue_insn) ||
                    (prologue_insn.gpr_write_mask &
                     (gpr_bit(4) | gpr_bit(5))) != 0) {
                    break;
                }
                if (states_[i].structural_noop) {
                    i = next_contiguous(i);
                    continue;
                }
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (prologue_insn.gpr_write_mask & kSaveMask));
                i = next_contiguous(i);
                continue;
            }
        } else {
            ok = false;
        }
        if (!ok) {
            saved_regs.clear();
            gs_recognized = false;
        }

        struct GsEpilogueMatch {
            std::size_t mov = kNpos;
            std::size_t xor_index = kNpos;
            std::size_t call = kNpos;
            bool alias = false;
        };
        std::vector<GsEpilogueMatch> gs_matches;
        bool gs_keep = false;
        if (ok && gs_recognized) {
            const auto gs_slot_ok = [&](std::int64_t disp) {
                for (const std::int32_t slot : gs_slots) {
                    if (disp == static_cast<std::int64_t>(slot)) return true;
                }
                return false;
            };
            const auto is_ecx_mov_from_slot = [&](const DecodedInsn& d) {
                if (d.op != Op::Mov || d.operand_count != 2 || d.lock ||
                    d.rep != 0 || d.seg_override != SegOverride::None ||
                    d.flow != FlowClass::None) {
                    return false;
                }
                const Operand& dst = d.operands[0];
                const Operand& src = d.operands[1];
                if (dst.kind != OperandKind::Reg ||
                    dst.reg.cls != RegClass::Gpr32 || dst.reg.index != 1 ||
                    dst.width_bits != 32 || !dst.write || dst.read) {
                    return false;
                }
                if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
                    src.mem.address_width_bits != 32 ||
                    !src.mem.has_base || !src.mem.has_disp ||
                    src.mem.base.cls != RegClass::Gpr32 ||
                    src.mem.base.index != 5 || src.mem.has_index ||
                    is_fsgs_segment(src.mem.segment) ||
                    src.mem.disp >= 0) {
                    return false;
                }
                return gs_slot_ok(src.mem.disp);
            };
            const auto is_xor_ecx_ebp = [&](const DecodedInsn& d) {
                return d.op == Op::Xor && d.operand_count == 2 && !d.lock &&
                       d.rep == 0 &&
                       d.seg_override == SegOverride::None &&
                       d.flow == FlowClass::None &&
                       is_gpr32_reg(d.operands[0], 1) &&
                       is_gpr32_reg(d.operands[1], 5);
            };
            const auto is_gs_interlude = [&](const DecodedInsn& d) {
                if (d.op == Op::Pop) {
                    if (d.operand_count != 1) return false;
                    const Operand& o = d.operands[0];
                    if (o.kind != OperandKind::Reg ||
                        o.reg.cls != RegClass::Gpr32) {
                        return false;
                    }
                    const u8 r = o.reg.index;
                    return r == 3 || r == 6 || r == 7;
                }
                return is_epilogue_interlude(d);
            };
            const auto match_ebp = [&](std::size_t call_index,
                                       GsEpilogueMatch* out) {
                const DecodedInsn& call = insns_[call_index];
                if (call.op != Op::Call ||
                    call.flow != FlowClass::Call ||
                    call.branch != BranchKind::Direct ||
                    !call.branch_target.has_value()) {
                    return false;
                }
                std::size_t cursor = call_index;
                std::size_t xor_index = kNpos;
                while (cursor > 0) {
                    const std::size_t p = cursor - 1;
                    if (block_of_insn(p) != block_of_insn(call_index)) break;
                    if (insns_[p].ea + insns_[p].length !=
                        insns_[cursor].ea) {
                        break;
                    }
                    if (is_xor_ecx_ebp(insns_[p])) {
                        xor_index = p;
                        break;
                    }
                    if (!is_gs_interlude(insns_[p])) break;
                    // The cookie check value in ECX must not be clobbered
                    // between the xor and the helper call.
                    if (!is_epilogue_noop(insns_[p]) &&
                        (insns_[p].gpr_write_mask & gpr_bit(1)) != 0) {
                        return false;
                    }
                    cursor = p;
                }
                if (xor_index == kNpos) return false;
                cursor = xor_index;
                std::size_t mov_index = kNpos;
                while (cursor > 0) {
                    const std::size_t p = cursor - 1;
                    if (block_of_insn(p) != block_of_insn(call_index)) break;
                    if (insns_[p].ea + insns_[p].length !=
                        insns_[cursor].ea) {
                        break;
                    }
                    if (is_ecx_mov_from_slot(insns_[p])) {
                        mov_index = p;
                        break;
                    }
                    if (!is_gs_interlude(insns_[p]) &&
                        !plain_add_esp_cleanup_delta(insns_[p], nullptr)) {
                        break;
                    }
                    // The loaded cookie value in ECX must survive from the
                    // mov to the xor.
                    if (!is_epilogue_noop(insns_[p]) &&
                        (insns_[p].gpr_write_mask & gpr_bit(1)) != 0) {
                        return false;
                    }
                    cursor = p;
                }
                if (mov_index == kNpos) return false;
                out->mov = mov_index;
                out->xor_index = xor_index;
                out->call = call_index;
                out->alias = false;
                return true;
            };
            const auto match_alias = [&](std::size_t call_index,
                                         GsEpilogueMatch* out) {
                if (!has_seh_slot || call_index < 2) return false;
                const DecodedInsn& call = insns_[call_index];
                if (call.op != Op::Call ||
                    call.flow != FlowClass::Call ||
                    call.branch != BranchKind::Direct ||
                    !call.branch_target.has_value()) {
                    return false;
                }
                const std::size_t x_i = call_index - 1;
                const std::size_t m_i = call_index - 2;
                if (insns_[m_i].ea + insns_[m_i].length != insns_[x_i].ea ||
                    insns_[x_i].ea + insns_[x_i].length != call.ea ||
                    block_of_insn(m_i) != block_of_insn(call_index) ||
                    block_of_insn(x_i) != block_of_insn(call_index)) {
                    return false;
                }
                const DecodedInsn& x = insns_[x_i];
                if (x.op != Op::Xor || x.operand_count != 2 || x.lock ||
                    x.rep != 0 ||
                    x.seg_override != SegOverride::None ||
                    x.flow != FlowClass::None ||
                    !is_gpr32_reg(x.operands[0], 1) ||
                    x.operands[1].kind != OperandKind::Reg ||
                    x.operands[1].reg.cls != RegClass::Gpr32 ||
                    x.operands[1].width_bits != 32) {
                    return false;
                }
                const u8 key = x.operands[1].reg.index;
                if (key == 1 || key == 4 || key == 5) return false;
                const DecodedInsn& m = insns_[m_i];
                if (m.op != Op::Mov || m.operand_count != 2 || m.lock ||
                    m.rep != 0 ||
                    m.seg_override != SegOverride::None ||
                    m.flow != FlowClass::None ||
                    !is_gpr32_reg(m.operands[0], 1) ||
                    !m.operands[0].write || m.operands[0].read) {
                    return false;
                }
                const Operand& src = m.operands[1];
                if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
                    src.mem.address_width_bits != 32 ||
                    !src.mem.has_base || !src.mem.has_disp ||
                    src.mem.base.cls != RegClass::Gpr32 ||
                    src.mem.has_index || is_fsgs_segment(src.mem.segment)) {
                    return false;
                }
                const u8 base = src.mem.base.index;
                if (base == 1 || base == 4 || base == 5) return false;
                if (!gs_slot_ok(static_cast<std::int64_t>(seh_slot) +
                                src.mem.disp)) {
                    return false;
                }
                // The key register must be `lea key, [base + (-seh_slot)]`
                // (the EBP value reconstructed from the SEH frame pointer),
                // and base must come from the establisher-frame stack slot.
                bool key_found = false;
                for (std::size_t k = m_i; k-- > 0;) {
                    if (block_of_insn(k) != block_of_insn(call_index)) break;
                    const DecodedInsn& d = insns_[k];
                    if (d.op == Op::Call) continue;
                    if ((d.gpr_write_mask & gpr_bit(key)) == 0) continue;
                    if (d.op == Op::Lea && d.operand_count == 2 &&
                        !d.lock && d.rep == 0 &&
                        d.seg_override == SegOverride::None &&
                        d.flow == FlowClass::None &&
                        is_gpr32_reg(d.operands[0], key) &&
                        d.operands[1].kind == OperandKind::Mem &&
                        d.operands[1].width_bits == 32 &&
                        d.operands[1].mem.address_width_bits == 32 &&
                        d.operands[1].mem.has_base &&
                        d.operands[1].mem.base.cls == RegClass::Gpr32 &&
                        d.operands[1].mem.base.index == base &&
                        !d.operands[1].mem.has_index &&
                        d.operands[1].mem.has_disp &&
                        d.operands[1].mem.disp ==
                            -static_cast<std::int64_t>(seh_slot)) {
                        key_found = true;
                    }
                    break;
                }
                if (!key_found) return false;
                bool base_found = false;
                for (std::size_t k = m_i; k-- > 0;) {
                    if (block_of_insn(k) != block_of_insn(call_index)) break;
                    const DecodedInsn& d = insns_[k];
                    if (d.op == Op::Call) continue;
                    if ((d.gpr_write_mask & gpr_bit(base)) == 0) continue;
                    if (d.op == Op::Mov && d.operand_count == 2 &&
                        !d.lock && d.rep == 0 &&
                        d.seg_override == SegOverride::None &&
                        d.flow == FlowClass::None &&
                        is_gpr32_reg(d.operands[0], base) &&
                        d.operands[1].kind == OperandKind::Mem &&
                        d.operands[1].width_bits == 32 &&
                        d.operands[1].mem.address_width_bits == 32 &&
                        d.operands[1].mem.has_base &&
                        d.operands[1].mem.base.cls == RegClass::Gpr32 &&
                        d.operands[1].mem.base.index == 4 &&
                        !d.operands[1].mem.has_index) {
                        base_found = true;
                    }
                    break;
                }
                if (!base_found) return false;
                out->mov = m_i;
                out->xor_index = x_i;
                out->call = call_index;
                out->alias = true;
                return true;
            };

            std::set<std::size_t> gs_call_set;
            for (std::size_t k = 0; k < insns_.size(); ++k) {
                if (insns_[k].op != Op::Call) continue;
                GsEpilogueMatch match;
                if (match_ebp(k, &match) || match_alias(k, &match)) {
                    gs_matches.push_back(match);
                    gs_call_set.insert(k);
                }
            }
            std::set<guest_ea> helper_targets;
            for (const GsEpilogueMatch& match : gs_matches) {
                helper_targets.insert(*insns_[match.call].branch_target);
            }
            // A function may carry a prologue cookie without any check
            // (the cookie slot is then simply dead). That case stays
            // structural; only a call to the cookie helper that is not
            // covered by a recognized shape fails closed.
            bool covered = true;
            for (std::size_t k = 0; k < insns_.size() && covered; ++k) {
                const DecodedInsn& d = insns_[k];
                if (d.op != Op::Call ||
                    d.branch != BranchKind::Direct ||
                    !d.branch_target.has_value()) {
                    continue;
                }
                if (helper_targets.count(*d.branch_target) != 0 &&
                    gs_call_set.count(k) == 0) {
                    covered = false;
                }
            }
            bool slot_safe = covered;
            for (std::size_t k = 0; k < insns_.size() && slot_safe; ++k) {
                if (prologue_gs.count(k) != 0) continue;
                bool epilogue_mov = false;
                for (const GsEpilogueMatch& match : gs_matches) {
                    if (!match.alias && match.mov == k) {
                        epilogue_mov = true;
                        break;
                    }
                }
                if (epilogue_mov) continue;
                const DecodedInsn& d = insns_[k];
                for (u8 oi = 0; oi < d.operand_count && slot_safe; ++oi) {
                    for (const std::int32_t slot : gs_slots) {
                        if (operand_overlaps_ebp_cookie_slot(
                                d.operands[oi], slot)) {
                            slot_safe = false;
                            break;
                        }
                    }
                }
            }
            gs_keep = slot_safe;
        }

        if (ok) {
            for (const std::size_t index : candidate) {
                if (prologue_gs.count(index) != 0 && !gs_keep) continue;
                const bool in_fuzzy_setup =
                    fuzzy_sp_aligned() && fuzzy_sp_ebp_setup_idx_ != kNpos &&
                    index <= fuzzy_sp_ebp_setup_idx_;
                mark(index,
                     !in_fuzzy_setup &&
                         (is_sub_add_esp_imm(insns_[index]) ||
                          prologue_ecx.count(index) != 0 ||
                          prologue_gs_clear.count(index) != 0));
                states_[index].prologue = true;
            }
        }
        if (gs_keep) {
            for (const GsEpilogueMatch& match : gs_matches) {
                mark(match.mov, false);
                mark(match.xor_index, false);
                mark(match.call, true);
            }
        }
        std::set<u8> prologue_saved = saved_regs;
        for (std::size_t r = 0; r < insns_.size(); ++r) {
            const bool is_ret = insns_[r].op == Op::Ret;
            bool tail_jump = false;
            if (insns_[r].flow == FlowClass::Jump) {
                if (insns_[r].branch != BranchKind::Direct ||
                    !insns_[r].branch_target ||
                    index_by_ea_.find(*insns_[r].branch_target) ==
                        index_by_ea_.end()) {
                    tail_jump = true;
                }
            }
            if (!is_ret && !tail_jump) continue;
            std::size_t current = r;
            std::size_t j = r;
            // S2 (pop_without_push): only a Ret tail may step over the
            // bounded, whitelisted epilogue interludes below. The interludes
            // stay non-structural and are lowered normally; only the
            // prologue-saved pops are skipped. `interlude_live` is the set of
            // registers whose value (if restored by a pop) would be read by
            // a later interlude; writes between the read and the pop kill
            // the dependency (e.g. the cookie check rewrites ECX).
            std::size_t interlude_steps = 0;
            u8 interlude_live = 0;
            // Callee-saved registers already restored by an epilogue pop
            // seen later in forward order (already walked over backwards).
            u8 restored_save_mask = 0;
            bool current_interlude = false;
            bool saw_frame_epilogue = false;
            while (j > 0) {
                if (is_ret && saw_frame_epilogue) {
                    const std::size_t cur_block = block_of_insn(current);
                    if (cur_block != kNpos && cur_block < blocks_.size() &&
                        current == blocks_[cur_block].begin &&
                        block_preds_[cur_block].size() == 2) {
                        const u8 kCalleeSaveMask = static_cast<u8>(
                            gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
                        std::size_t pred_branch = kNpos;
                        std::size_t pred_then = kNpos;
                        for (int idx = 0; idx < 2; ++idx) {
                            const std::size_t p =
                                block_preds_[cur_block][idx];
                            const std::size_t t =
                                block_preds_[cur_block][1 - idx];
                            if (p >= blocks_.size() || t >= blocks_.size()) {
                                continue;
                            }
                            if (blocks_[p].end <= blocks_[p].begin ||
                                blocks_[p].succ.size() != 2) {
                                continue;
                            }
                            const std::size_t jcc_idx = blocks_[p].end - 1;
                            const DecodedInsn& jcc = insns_[jcc_idx];
                            if (jcc.op != Op::Jcc || !jcc.branch_target ||
                                *jcc.branch_target !=
                                    blocks_[cur_block].start) {
                                continue;
                            }
                            if (fallthrough_block(p) != t) continue;
                            if (block_preds_[t].size() != 1 ||
                                block_preds_[t][0] != p ||
                                blocks_[t].succ.size() != 1 ||
                                blocks_[t].succ[0] != cur_block) {
                                continue;
                            }
                            pred_branch = p;
                            pred_then = t;
                            break;
                        }
                        if (pred_branch != kNpos && pred_then != kNpos) {
                            const std::size_t jcc_idx =
                                blocks_[pred_branch].end - 1;
                            const std::size_t t_start =
                                blocks_[pred_then].begin;
                            const std::size_t t_end = blocks_[pred_then].end;
                            const std::size_t t_len = t_end - t_start;
                            bool diamond_ok =
                                t_len > 0 &&
                                jcc_idx > blocks_[pred_branch].begin &&
                                interlude_steps + t_len + 2 <=
                                    kMaxEpilogueInterludes;
                            if (diamond_ok) {
                                const DecodedInsn& flag_insn =
                                    insns_[jcc_idx - 1];
                                const DecodedInsn& jcc_insn = insns_[jcc_idx];
                                if (flag_insn.ea + flag_insn.length !=
                                        jcc_insn.ea ||
                                    (flag_insn.op != Op::Test &&
                                     flag_insn.op != Op::Cmp) ||
                                    !is_stack_neutral_interlude(flag_insn) ||
                                    ((flag_insn.gpr_write_mask &
                                      kCalleeSaveMask) &
                                     ~restored_save_mask) != 0) {
                                    diamond_ok = false;
                                }
                            }
                            if (diamond_ok) {
                                for (std::size_t k = t_start; k < t_end; ++k) {
                                    const DecodedInsn& tins = insns_[k];
                                    if (!is_stack_neutral_interlude(tins)) {
                                        diamond_ok = false;
                                        break;
                                    }
                                    if (!is_epilogue_noop(tins) &&
                                        ((tins.gpr_write_mask &
                                          kCalleeSaveMask) &
                                         ~restored_save_mask) != 0) {
                                        diamond_ok = false;
                                        break;
                                    }
                                }
                            }
                            if (diamond_ok) {
                                // Propagate liveness backwards over both arms
                                // of `if (cond) { T; } B` and then over
                                // `test/cmp; jcc` so no pop in P clobbers a
                                // register read in T, B, or the branch test.
                                u8 live_through_t = interlude_live;
                                for (std::size_t k = t_end; k-- > t_start;) {
                                    const DecodedInsn& tins = insns_[k];
                                    if (!is_epilogue_noop(tins)) {
                                        live_through_t = static_cast<u8>(
                                            (live_through_t &
                                             ~tins.gpr_write_mask) |
                                            tins.gpr_read_mask);
                                    }
                                }
                                u8 new_live = static_cast<u8>(
                                    interlude_live | live_through_t);
                                const DecodedInsn& jcc_insn = insns_[jcc_idx];
                                new_live = static_cast<u8>(
                                    (new_live & ~jcc_insn.gpr_write_mask) |
                                    jcc_insn.gpr_read_mask);
                                const std::size_t flag_idx = jcc_idx - 1;
                                const DecodedInsn& flag_insn = insns_[flag_idx];
                                new_live = static_cast<u8>(
                                    (new_live & ~flag_insn.gpr_write_mask) |
                                    flag_insn.gpr_read_mask);
                                interlude_live = new_live;
                                interlude_steps += t_len + 2;
                                current = flag_idx;
                                current_interlude = true;
                                j = flag_idx;
                                continue;
                            }
                        }
                    }
                }
                const std::size_t prev = j - 1;
                if (insns_[prev].ea + insns_[prev].length !=
                    insns_[current].ea) {
                    break;
                }
            const DecodedInsn& insn = insns_[prev];
            bool epilogue = false;
            if (insn.op == Op::Pop && insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[0].reg.cls == RegClass::Gpr32) {
                    const u8 reg = insn.operands[0].reg.index;
                    if ((reg == 5 || prologue_saved.count(reg) != 0) &&
                        (interlude_live & gpr_bit(reg)) == 0) {
                        epilogue = true;
                    }
                } else if (insn.op == Op::Leave) {
                    if (frame == abi::BodyFrameKind::StandardEbp ||
                        frame == abi::BodyFrameKind::EhEbp) {
                        epilogue = true;
                    }
                } else if (is_mov_esp_ebp(insn)) {
                    const bool next_ok =
                        current == r || current_interlude ||
                        (current < states_.size() &&
                         states_[current].structural);
                    if (next_ok &&
                        (frame == abi::BodyFrameKind::StandardEbp ||
                         frame == abi::BodyFrameKind::EhEbp)) {
                        epilogue = true;
                    }
                } else if (is_lea_esp_ebp_neg(insn)) {
                    const bool next_structural =
                        current < states_.size() &&
                        current < insns_.size() &&
                        states_[current].structural;
                    const bool next_epilogue_ok =
                        next_structural &&
                        (insns_[current].op == Op::Pop ||
                         insns_[current].op == Op::Leave ||
                         is_mov_esp_ebp(insns_[current]) ||
                         is_eh_epilog3_tail(insns_, current));
                    if (next_epilogue_ok &&
                        (frame == abi::BodyFrameKind::StandardEbp ||
                         frame == abi::BodyFrameKind::EhEbp)) {
                        epilogue = true;
                    }
                } else if (fuzzy_sp_aligned() && is_mov_esp_ebx(insn)) {
                    const bool next_ok =
                        current < insns_.size() &&
                        current < states_.size() &&
                        states_[current].structural &&
                        is_pop_ebx_exact(insns_[current]);
                    if (next_ok) {
                        epilogue = true;
                    }
                }
                // P1c (S1): EhEbp consecutive-epilogue dummy `pop ecx` after
                // the SEH restore `mov fs:[0], ecx`. Only a Ret-terminated
                // tail made entirely of already-recognized epilogue
                // instructions is eligible; tail jumps stay manual because
                // the callee may read ECX as `this`/an argument. This only
                // marks the pop structural (no save_pop assignment).
                if (!epilogue && is_ret &&
                    frame == abi::BodyFrameKind::EhEbp && ok &&
                    eh_structural_slot && prev > 0 &&
                    (interlude_live & gpr_bit(1)) == 0 &&
                    block_of_insn(prev) == block_of_insn(current) &&
                    block_of_insn(prev - 1) == block_of_insn(prev) &&
                    insn.op == Op::Pop && insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32 &&
                    insn.operands[0].reg.index == 1) {
                    const DecodedInsn& restore = insns_[prev - 1];
                    u8 write_reg = 0;
                    if (restore.ea + restore.length == insn.ea &&
                        is_fs0_write(restore, &write_reg) &&
                        write_reg == 1) {
                        epilogue = true;
                    }
                }
                if (!epilogue) {
                    bool skipped = false;
                    // Paired structural GS cookie check: the pre-pass already
                    // proved the shape and the cookie slot pairing. Each
                    // matched part is stepped over as an individual
                    // interlude so callee-save pops / harmless interludes
                    // that split the triple are still matched normally.
                    if (gs_keep) {
                        bool gs_part = false;
                        for (const GsEpilogueMatch& match : gs_matches) {
                            if (match.mov == prev ||
                                match.xor_index == prev ||
                                match.call == prev) {
                                gs_part = true;
                                break;
                            }
                        }
                        if (gs_part &&
                            block_of_insn(prev) ==
                                block_of_insn(current)) {
                            if (interlude_steps >=
                                kMaxEpilogueInterludes) {
                                break;
                            }
                            const DecodedInsn& part = insns_[prev];
                            interlude_live = static_cast<u8>(
                                (interlude_live &
                                 ~part.gpr_write_mask) |
                                part.gpr_read_mask);
                            ++interlude_steps;
                            current = prev;
                            current_interlude = true;
                            j = prev;
                            skipped = true;
                        }
                    }
                    if (!skipped) {
                    if (!is_ret) break;
                    // GS cookie check triple, in backwards order: the Call is
                    // the current `prev` and the Mov is two instructions
                    // earlier. The Call is only accepted as part of this
                    // exact triple.
                    if (prev >= 2 &&
                        is_gs_cookie_check(insns_[prev - 2],
                                           insns_[prev - 1], insns_[prev]) &&
                        insns_[prev - 2].ea + insns_[prev - 2].length ==
                            insns_[prev - 1].ea &&
                        insns_[prev - 1].ea + insns_[prev - 1].length ==
                            insns_[prev].ea &&
                        block_of_insn(prev - 2) == block_of_insn(prev) &&
                        block_of_insn(prev - 1) == block_of_insn(prev) &&
                        block_of_insn(prev) == block_of_insn(current)) {
                        if (interlude_steps + 3 > kMaxEpilogueInterludes) {
                            break;
                        }
                        for (std::size_t k = prev + 1; k-- > prev - 2;) {
                            const DecodedInsn& part = insns_[k];
                            interlude_live = static_cast<u8>(
                                (interlude_live & ~part.gpr_write_mask) |
                                part.gpr_read_mask);
                        }
                        interlude_steps += 3;
                        current = prev - 2;
                        current_interlude = true;
                        j = prev - 2;
                        skipped = true;
                    } else if (is_stack_neutral_interlude(insn)) {
                        const u8 kCalleeSaveMask = static_cast<u8>(
                            gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
                        const u8 written =
                            static_cast<u8>(insn.gpr_write_mask &
                                            kCalleeSaveMask);
                        // A callee-saved register may only be written once
                        // its restore pop has already been matched later in
                        // forward order.
                        const bool noop = is_epilogue_noop(insn);
                        if (!noop &&
                            (written & ~restored_save_mask) != 0) {
                            break;
                        }
                        if (interlude_steps >= kMaxEpilogueInterludes) break;
                        if (block_of_insn(prev) != block_of_insn(current)) {
                            break;
                        }
                        if (!noop) {
                            interlude_live = static_cast<u8>(
                                (interlude_live & ~insn.gpr_write_mask) |
                                insn.gpr_read_mask);
                        }
                        ++interlude_steps;
                        current = prev;
                        current_interlude = true;
                        j = prev;
                        skipped = true;
                    }
                    }
                    if (!skipped) break;
                    continue;
                }
                if (insn.op == Op::Pop && insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32) {
                    const u8 reg = insn.operands[0].reg.index;
                    restored_save_mask = static_cast<u8>(
                        restored_save_mask | gpr_bit(reg));
                    if (reg == 5) {
                        saw_frame_epilogue = true;
                    }
                    if (reg == 3 || reg == 6 || reg == 7) {
                        states_[prev].save_pop = true;
                        states_[prev].save_pop_reg = reg;
                    }
                } else if (insn.op == Op::Leave || is_mov_esp_ebp(insn)) {
                    saw_frame_epilogue = true;
                }
                mark(prev, true);
                current = prev;
                current_interlude = false;
                j = prev;
            }
        }
    }

    // StandardEbp/EhEbp epilogue tail to an internal frameless return chunk:
    // `pop ebp; jmp loc_chunk` where loc_chunk never touches EBP, contains no
    // indirect jumps or frame-teardown ops, never branches back into the
    // jmp block or entry, and every exit is Ret / Trap / external direct jmp.
    if (in_.facts != nullptr &&
        (in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
         in_.facts->frame == abi::BodyFrameKind::EhEbp)) {
        const auto is_plain_pop_ebp = [](const DecodedInsn& insn) {
            return insn.op == Op::Pop && !insn.lock && insn.rep == 0 &&
                   insn.seg_override == SegOverride::None &&
                   insn.operand_count == 1 &&
                   insn.operands[0].kind == OperandKind::Reg &&
                   insn.operands[0].reg.cls == RegClass::Gpr32 &&
                   insn.operands[0].reg.index == 5 &&
                   insn.operands[0].width_bits == 32;
        };
        const auto insn_touches_ebp = [](const DecodedInsn& insn) {
            if (insn.op == Op::Leave) {
                return true;
            }
            if ((insn.gpr_read_mask & gpr_bit(5)) != 0 ||
                (insn.gpr_write_mask & gpr_bit(5)) != 0) {
                return true;
            }
            for (u8 k = 0; k < insn.operand_count; ++k) {
                const Operand& op = insn.operands[k];
                if (op.kind == OperandKind::Reg &&
                    (op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16) &&
                    op.reg.index == 5) {
                    return true;
                }
                if (op.kind == OperandKind::Mem) {
                    if (op.mem.has_base &&
                        (op.mem.base.cls == RegClass::Gpr32 ||
                         op.mem.base.cls == RegClass::Gpr16) &&
                        op.mem.base.index == 5) {
                        return true;
                    }
                    if (op.mem.has_index &&
                        (op.mem.index.cls == RegClass::Gpr32 ||
                         op.mem.index.cls == RegClass::Gpr16) &&
                        op.mem.index.index == 5) {
                        return true;
                    }
                }
            }
            return false;
        };
        for (std::size_t j = 1; j < insns_.size(); ++j) {
            const DecodedInsn& jmp = insns_[j];
            if (jmp.op != Op::Jmp || jmp.branch != BranchKind::Direct ||
                !jmp.branch_target.has_value() || jmp.lock || jmp.rep != 0 ||
                jmp.seg_override != SegOverride::None) {
                continue;
            }
            if (states_[j - 1].structural || !is_plain_pop_ebp(insns_[j - 1])) {
                continue;
            }
            const std::size_t jb = block_of_insn(j);
            if (jb == kNpos || block_of_insn(j - 1) != jb) continue;
            if (insns_[j - 1].ea + insns_[j - 1].length != jmp.ea) continue;
            const std::size_t tb = block_for_start(*jmp.branch_target);
            if (tb == kNpos || tb >= blocks_.size() || !blocks_[tb].reachable ||
                tb == jb || tb == entry_block_) {
                continue;
            }
            std::set<std::size_t> visited;
            std::vector<std::size_t> work = {tb};
            bool ok = true;
            while (ok && !work.empty()) {
                const std::size_t u = work.back();
                work.pop_back();
                if (!visited.insert(u).second) continue;
                if (u == jb || u == entry_block_ || u >= blocks_.size() ||
                    blocks_[u].end <= blocks_[u].begin) {
                    ok = false;
                    break;
                }
                for (std::size_t idx = blocks_[u].begin;
                     idx < blocks_[u].end; ++idx) {
                    const DecodedInsn& ci = insns_[idx];
                    if (insn_touches_ebp(ci)) {
                        ok = false;
                        break;
                    }
                    if (ci.op == Op::Call) {
                        if (ci.branch != BranchKind::Direct ||
                            !ci.branch_target.has_value() ||
                            *ci.branch_target == kAllocaProbe16Ea ||
                            eh_target_for_site(idx) != nullptr) {
                            ok = false;
                            break;
                        }
                    } else if (ci.op == Op::Jmp &&
                               ci.branch != BranchKind::Direct) {
                        ok = false;
                        break;
                    } else if (ci.op == Op::Jcc &&
                               ci.branch != BranchKind::Direct) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                const DecodedInsn& last = insns_[blocks_[u].end - 1];
                if (last.op == Op::Ret || last.flow == FlowClass::Trap) {
                    continue;
                }
                if (last.op == Op::Jmp && last.branch == BranchKind::Direct &&
                    last.branch_target.has_value()) {
                    const std::size_t target_b =
                        block_for_start(*last.branch_target);
                    if (target_b == kNpos) {
                        continue;  // external direct tail jump
                    }
                    work.push_back(target_b);
                    continue;
                }
                if (last.op == Op::Jcc && last.branch == BranchKind::Direct &&
                    last.branch_target.has_value()) {
                    const std::size_t taken_b =
                        block_for_start(*last.branch_target);
                    if (taken_b == kNpos) {
                        ok = false;
                        break;
                    }
                    const std::size_t next_b =
                        block_for_start(last.ea + last.length);
                    if (next_b == kNpos) {
                        ok = false;
                        break;
                    }
                    work.push_back(taken_b);
                    work.push_back(next_b);
                    continue;
                }
                const std::size_t next_b =
                    block_for_start(last.ea + last.length);
                if (next_b == kNpos) {
                    ok = false;
                    break;
                }
                work.push_back(next_b);
            }
            if (ok) {
                mark(j - 1, true);
            }
        }
    }

    // A collapsed tail target merged into this instruction range may start
    // with its own `mov edi,edi; push ebp; mov ebp,esp` prologue. Recognize
    // that second prologue only when its block begins at the target of a
    // direct unconditional jmp (never at entry), the leading noop prefix is
    // skipped, and push ebp + mov ebp,esp are contiguous. Both instructions
    // are marked together: the mov is the frame anchor and the push must not
    // become a pending call argument.
    for (std::size_t j = 0; j < insns_.size(); ++j) {
        const DecodedInsn& jmp = insns_[j];
        if (jmp.op != Op::Jmp || jmp.branch != BranchKind::Direct ||
            !jmp.branch_target.has_value() || jmp.lock || jmp.rep != 0 ||
            jmp.seg_override != SegOverride::None) {
            continue;
        }
        const auto target_it = index_by_ea_.find(*jmp.branch_target);
        if (target_it == index_by_ea_.end()) continue;
        const std::size_t t = target_it->second;
        if (t == entry_index_ || t >= insns_.size()) continue;
        const std::size_t block = block_of_insn(t);
        if (block == kNpos || block >= blocks_.size() ||
            blocks_[block].begin != t) {
            continue;
        }
        std::size_t first = t;
        while (first < blocks_[block].end &&
               states_[first].structural_noop &&
               insns_[first].op != Op::Push) {
            ++first;
        }
        if (first + 1 >= blocks_[block].end) continue;
        u8 preg = 0;
        if (!is_push_reg(insns_[first], &preg) || preg != 5) continue;
        const std::size_t next = next_contiguous(first);
        if (next == kNpos || next >= blocks_[block].end ||
            !is_mov_ebp_esp(insns_[next])) {
            continue;
        }
        mark(first, false);
        mark(next, false);
    }

    // Any stack-pointer adjustment is structural and clears pending.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].prologue) continue;
        if (is_sub_add_esp_imm(insns_[i])) {
            mark(i, true);
        }
    }
    // Recognize out-argument reservations over the blanket clear. Only an
    // exact same-block write-then-call shape becomes a pending extension.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (insns_[i].op != Op::Sub || !is_sub_add_esp_imm(insns_[i])) {
            continue;
        }
        const std::size_t slots = classify_arg_reserve(i);
        if (slots == 0) continue;
        states_[i].structural = true;
        states_[i].clears_pending = false;
        states_[i].reserve_slots = slots;
        const std::size_t block = block_of_insn(i);
        std::int64_t push_bytes = 0;
        bool has_alias = false;
        u8 alias_reg = 0;
        std::int64_t alias_push_bytes = 0;
        for (std::size_t j = i + 1;
             block != kNpos && block < blocks_.size() &&
             j < blocks_[block].end;
             ++j) {
            if (insns_[j].op == Op::Call) break;
            const DecodedInsn& dj = insns_[j];
            if (dj.op == Op::Mov && dj.operand_count == 2 && !dj.lock &&
                dj.rep == 0 && dj.seg_override == SegOverride::None &&
                dj.operands[0].kind == OperandKind::Reg &&
                dj.operands[0].reg.cls == RegClass::Gpr32 &&
                dj.operands[0].reg.index != 4 &&
                dj.operands[1].kind == OperandKind::Reg &&
                dj.operands[1].reg.cls == RegClass::Gpr32 &&
                dj.operands[1].reg.index == 4) {
                has_alias = true;
                alias_reg = dj.operands[0].reg.index;
                alias_push_bytes = push_bytes;
                mark(j, false);
                states_[j].structural_noop = true;
                states_[j].reserve_owner = i;
                states_[j].reserve_alias_mov = true;
                continue;
            }
            states_[j].reserve_owner = i;
            states_[j].reserve_push_bytes = push_bytes;
            if (has_alias) {
                states_[j].has_reserve_alias = true;
                states_[j].reserve_alias_reg = alias_reg;
                states_[j].reserve_alias_push_bytes = alias_push_bytes;
            }
            if (insns_[j].op == Op::Push) push_bytes += 4;
        }
    }

    // Save/restore pairs of callee-saved registers (function-level stack
    // matching, across blocks and calls). Executed after the structural
    // frame handling so prologue/epilogue pushes/pops participate.
    mark_save_pairs();
    // F-class save-pair recovery: a token-stack proof over the remaining
    // non-structural callee-saved pushes/pops (delayed saves, branch saves,
    // frameless saves, caller-cleanup calls, ...). Runs after the existing
    // prologue/epilogue and mark_save_pairs() passes so it only handles what
    // those passes left unpaired.
    recover_save_pairs_by_token();
    // A proven non-entry callee-saved save push may reach several epilogues
    // (early returns and the shared tail). Pair every matching restore pop it
    // dominates: the push is already structural, so the restore is not part
    // of the pending argument stack either.
    mark_dominating_save_pops();
    pair_shrink_wrapped_callee_saves();

    // F1 (frame_register_read): EhEbp SEH saved-ESP store. Scan every decoded
    // instruction (the full function, including out-of-line chunks) and only
    // mark the store structural when the [ebp-0x10] byte range is written by
    // such stores and nothing else reads, computes the address of, or writes
    // any overlapping byte.
    if (frame_recognized() &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp) {
        bool any_store = false;
        bool slot_write_only = true;
        for (std::size_t i = 0; i < insns_.size(); ++i) {
            const DecodedInsn& insn = insns_[i];
            for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
                if (!operand_overlaps_eh_saved_esp_slot(
                        insn.operands[op_index])) {
                    continue;
                }
                if (op_index == 0 && is_eh_saved_esp_store(insn)) {
                    any_store = true;
                } else {
                    slot_write_only = false;
                }
            }
        }
        if (any_store && slot_write_only) {
            for (std::size_t i = 0; i < insns_.size(); ++i) {
                if (is_eh_saved_esp_store(insns_[i])) mark(i, false);
            }
        }
    }

    // After every structural marker (prologue, later sub/add esp, save pairs
    // and recovered save tokens), save the whole-function EBP depth P.
    compute_frame_depth();
}

bool Lowerer::register_written_before(std::size_t push_index, u8 reg) const {
    const u8 bit = gpr_bit(reg);
    const std::size_t push_block = block_of_insn(push_index);
    if (push_block == kNpos || entry_block_ == kNpos ||
        entry_block_ >= blocks_.size()) {
        for (std::size_t j = 0; j < push_index; ++j) {
            if (states_[j].structural_noop) continue;
            if ((insns_[j].gpr_write_mask & bit) != 0) return true;
        }
        return false;
    }
    for (std::size_t j = blocks_[push_block].begin; j < push_index; ++j) {
        if (states_[j].structural_noop) continue;
        if ((insns_[j].gpr_write_mask & bit) != 0) return true;
    }
    if (push_block == entry_block_) return false;
    const std::size_t nb = blocks_.size();
    std::vector<u8> from_entry(nb, 0);
    std::vector<std::size_t> work;
    from_entry[entry_block_] = 1;
    work.push_back(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        if (b == push_block) continue;
        for (const std::size_t s : blocks_[b].succ) {
            if (s >= nb || !blocks_[s].reachable || from_entry[s]) continue;
            from_entry[s] = 1;
            work.push_back(s);
        }
    }
    if (!from_entry[push_block]) return true;
    std::vector<u8> seen(nb, 0);
    for (const std::size_t p : block_preds_[push_block]) {
        if (p < nb && p != push_block && from_entry[p] && !seen[p]) {
            seen[p] = 1;
            work.push_back(p);
        }
    }
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (std::size_t j = blocks_[b].begin; j < blocks_[b].end; ++j) {
            if (states_[j].structural_noop) continue;
            if ((insns_[j].gpr_write_mask & bit) != 0) return true;
        }
        for (const std::size_t p : block_preds_[b]) {
            if (p < nb && p != push_block && from_entry[p] && !seen[p]) {
                seen[p] = 1;
                work.push_back(p);
            }
        }
    }
    return false;
}

bool Lowerer::register_written_between(std::size_t push_index,
                                       std::size_t pop_index, u8 reg) const {
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = push_index + 1; j < pop_index; ++j) {
        if (states_[j].structural_noop) continue;
        if ((insns_[j].gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

long Lowerer::call_arg_estimate(std::size_t index) const {
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call) return 0;
    long typed_args = -1;
    if (insn.branch == BranchKind::Direct && insn.branch_target) {
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Import) {
            const EmitImportContract* contract =
                find_import_contract(target.slot_ea);
            u32 effect_words = 0;
            if (contract != nullptr &&
                contract->state == ImportContractState::Usable &&
                import_contract_stack_effect(*contract, &effect_words)) {
                return static_cast<long>(effect_words);
            }
        }
        if (target.kind == TargetKind::Typed && target.abi != nullptr) {
            u32 effect_words = 0;
            if (!target.abi->no_ret &&
                body_abi_stack_effect(*target.abi, &effect_words)) {
                if (target.abi->cleanup == abi::CleanupOwner::Callee) {
                    return static_cast<long>(effect_words);
                }
                if (target.abi->cleanup == abi::CleanupOwner::Caller) {
                    const std::size_t block = block_of_insn(index);
                    if (block != kNpos) {
                        for (std::size_t k = index + 1;
                             k < blocks_[block].end; ++k) {
                            std::size_t add_words = 0;
                            if (plain_add_esp_cleanup_delta(insns_[k],
                                                            &add_words) &&
                                add_words > 0) {
                                return 0;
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
                }
            }
            u32 max_off = 0;
            bool any = false;
            if (!target.abi->stack_params.empty()) {
                for (const abi::BodyStackArg& arg : target.abi->stack_params) {
                    max_off = std::max(max_off, arg.stack_off);
                    any = true;
                }
            } else {
                for (const u32 off : target.abi->stack_offsets) {
                    max_off = std::max(max_off, off);
                    any = true;
                }
            }
            typed_args = any ? static_cast<long>(max_off / 4u) + 1 : 0;
        }
    } else {
        if (const IndirectOverride* ov = find_indirect_override(insn.ea);
            ov != nullptr && ov->cleanup == abi::CleanupOwner::Callee) {
            return static_cast<long>(ov->stack_args);
        }
    }
    // The call consumes/clears all pushes in its argument region except the
    // leading callee-saved prefix (save candidates). For a typed call also
    // take the callee's own stack-argument count (frozen ABI) into account;
    // both are skipped by the backward save-pair scan.
    const std::size_t block = block_of_insn(index);
    if (block == kNpos) {
        return typed_args < 0 ? 0 : typed_args;
    }
    std::size_t boundary = blocks_[block].begin;
    for (std::size_t j = index; j-- > blocks_[block].begin;) {
        const DecodedInsn& prev = insns_[j];
        if (prev.op == Op::Call || is_sub_add_esp_imm(prev)) {
            boundary = j + 1;
            break;
        }
    }
    std::vector<u8> regs;
    for (std::size_t j = boundary; j < index; ++j) {
        if (states_[j].structural) continue;
        if (insns_[j].op != Op::Push) continue;
        u8 reg = 0xFF;
        if (!is_push_reg(insns_[j], &reg)) reg = 0xFF;
        regs.push_back(reg);
    }
    std::size_t prefix = 0;
    while (prefix < regs.size() && regs[prefix] != 0xFF &&
           is_save_reg(regs[prefix])) {
        ++prefix;
    }
    const long heuristic_args = static_cast<long>(regs.size() - prefix);
    if (typed_args < 0) return heuristic_args;
    return std::max(typed_args, heuristic_args);
}

std::size_t Lowerer::save_search(
    std::size_t block, std::size_t end_index, long depth, u8 target_reg,
    std::set<std::pair<std::size_t, long>>* active,
    std::map<std::pair<std::size_t, long>, std::size_t>* memo, long* budget,
    bool* hit_cycle) {
    if (*budget <= 0) return kNpos;
    const std::pair<std::size_t, long> key(block, depth);
    if (active->count(key) != 0) {
        if (hit_cycle) *hit_cycle = true;
        return kCycle;
    }
    const bool is_full_block = (end_index == blocks_[block].end);
    if (is_full_block && memo) {
        const auto it = memo->find(key);
        if (it != memo->end()) return it->second;
    }
    active->insert(key);
    std::size_t result = kNpos;
    bool failed = false;
    bool subtree_hit_cycle = false;
    const std::size_t begin = blocks_[block].begin;
    for (std::size_t i = end_index; i-- > begin;) {
        if (--(*budget) <= 0) {
            failed = true;
            break;
        }
        const DecodedInsn& insn = insns_[i];
        if (insn.op == Op::Push) {
            --depth;
            if (depth == 0) {
                u8 reg = 0;
                if (is_push_reg(insn, &reg) && reg == target_reg) {
                    result = i;
                } else {
                    failed = true;
                }
                break;
            }
        } else if (insn.op == Op::Pop) {
            ++depth;
        } else if (insn.op == Op::Call) {
            depth += call_arg_estimate(i);
        } else if (insn.op == Op::Leave) {
            ++depth;
        } else if (is_sub_add_esp_imm(insn)) {
            const std::int64_t raw = static_cast<std::int64_t>(
                static_cast<std::int32_t>(
                    static_cast<std::uint32_t>(insn.operands[1].imm)));
            if ((raw % 4) != 0) {
                failed = true;
                break;
            }
            const long delta = static_cast<long>(raw / 4);
            if (insn.op == Op::Add) {
                depth += delta;
            } else {
                depth -= delta;
            }
            if (depth <= 0) {
                failed = true;
                break;
            }
        }
        if (depth > 100000) {
            failed = true;
            break;
        }
    }
    if (!failed && result == kNpos && depth != 0) {
        // Reached the block start with an unsatisfied depth.
        if (block_preds_[block].empty()) {
            failed = true;
        } else {
            std::size_t common = kNpos;
            bool any = false;
            bool saw_cycle = false;
            bool saw_none = false;
            for (const std::size_t pred : block_preds_[block]) {
                bool pred_hit_cycle = false;
                const std::size_t found =
                    save_search(pred, blocks_[pred].end, depth, target_reg,
                                active, memo, budget, &pred_hit_cycle);
                if (pred_hit_cycle) subtree_hit_cycle = true;
                if (found == kCycle) {
                    saw_cycle = true;
                    continue;
                }
                if (found == kNpos) {
                    saw_none = true;
                    continue;
                }
                if (!any) {
                    common = found;
                    any = true;
                } else if (common != found) {
                    saw_none = true;
                }
            }
            if (any && !saw_none) {
                result = common;
            } else if (!any && saw_cycle && !saw_none) {
                result = kCycle;
            } else {
                failed = true;
            }
        }
    }
    active->erase(key);
    const std::size_t out = failed ? kNpos : result;
    if (is_full_block && memo && !subtree_hit_cycle && *budget > 0) {
        (*memo)[key] = out;
    }
    if (hit_cycle && subtree_hit_cycle) {
        *hit_cycle = true;
    }
    return out;
}

void Lowerer::mark_save_pairs() {
    for (std::size_t q = 0; q < insns_.size(); ++q) {
        const DecodedInsn& pop = insns_[q];
        if (states_[q].structural) continue;
        if (pop.op != Op::Pop || pop.operand_count != 1) continue;
        const Operand& dst = pop.operands[0];
        if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32) {
            continue;
        }
        const u8 reg = dst.reg.index;
        if (!is_save_reg(reg)) continue;
        const std::size_t block = block_of_insn(q);
        if (block == kNpos) continue;
        // The pop itself is not part of the scan.
        std::set<std::pair<std::size_t, long>> active;
        std::map<std::pair<std::size_t, long>, std::size_t> memo;
        long budget = 20000;
        const std::size_t found =
            save_search(block, q, 1, reg, &active, &memo, &budget, nullptr);
        if (found == kNpos || found == kCycle) continue;
        // The saved value must equal the function-entry value of the register:
        // nothing may have written the register before the push.
        if (register_written_before(found, reg)) continue;
        // If the register is an ABI parameter, the parameter variable is the
        // register itself; the pop can only be a no-op if the register was not
        // written between the push and the pop.
        if (is_abi_param_reg(reg) &&
            register_written_between(found, q, reg)) {
            continue;
        }
        states_[found].structural = true;
        states_[found].save_push = true;
        states_[q].structural = true;
        states_[q].save_pop = true;
        states_[q].save_pop_reg = reg;
    }
}

bool Lowerer::import_contract_stack_effect(const EmitImportContract& contract,
                                           u32* words) const {
    if (contract.state == ImportContractState::VarArgs) {
        // Variadic imports (e.g. wsprintfA) are cdecl: the caller cleans.
        *words = 0;
        return true;
    }
    if (contract.is_cdecl_varargs) return false;
    if (contract.state != ImportContractState::Usable) return false;
    if (contract.stack_slots > 16) return false;
    *words = contract.stack_slots;
    return true;
}

bool Lowerer::body_abi_stack_effect(const abi::BodyAbiResolution& abi,
                                    u32* words) const {
    if (!abi.generated || abi.width_unconfirmed || abi.type_unconfirmed) {
        return false;
    }
    if (abi.cleanup == abi::CleanupOwner::Unknown) return false;
    if (abi.cleanup == abi::CleanupOwner::Caller) {
        *words = 0;
        return true;
    }
    if (abi.cleanup != abi::CleanupOwner::Callee) return false;
    if (abi.ret_imm_bytes % 4 != 0) return false;
    *words = static_cast<u32>(abi.ret_imm_bytes / 4);
    return true;
}

u32 Lowerer::callee_stack_effect(std::size_t call_index, bool* known) const {
    *known = false;
    if (call_index >= insns_.size()) return 0;
    const DecodedInsn& insn = insns_[call_index];
    if (insn.op != Op::Call) return 0;
    u32 words = 0;
    if (insn.branch == BranchKind::Direct && insn.branch_target) {
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            body_abi_stack_effect(*target.abi, &words)) {
            *known = true;
            return words;
        }
        // Caller-only fallback: cleanup=Caller means the callee leaves every
        // argument on the stack, so its stack effect is exactly zero even when
        // argument widths/types are unconfirmed. Require Typed resolution so
        // wide-arg Unsupported targets stay fail-closed (their declared-slot
        // dual-use guard is only consulted on Typed targets).
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            target.abi->generated && !target.label_only &&
            target.abi->cleanup == abi::CleanupOwner::Caller) {
            *known = true;
            return 0;
        }
        if (target.kind == TargetKind::Import) {
            const EmitImportContract* contract =
                find_import_contract(target.slot_ea);
            if (contract != nullptr &&
                import_contract_stack_effect(*contract, &words)) {
                *known = true;
                return words;
            }
        }
        return 0;
    }
    if (const IndirectOverride* ov = find_indirect_override(insn.ea);
        ov != nullptr && ov->cleanup == abi::CleanupOwner::Callee) {
        *known = true;
        return static_cast<u32>(ov->stack_args);
    }
    if (call_index >= target_resolutions_.size()) return 0;
    const TargetResolutionInfo& resolution = target_resolutions_[call_index];
    if (resolution.resolution == TargetResolution::Import) {
        const guest_ea slot =
            resolution.has_slot ? resolution.slot_ea : resolution.resolved_ea;
        const EmitImportContract* contract = find_import_contract(slot);
        if (contract != nullptr &&
            import_contract_stack_effect(*contract, &words)) {
            *known = true;
            return words;
        }
    } else if (resolution.resolution ==
               TargetResolution::GroupFunction) {
        const TargetInfo target = resolve_target(resolution.resolved_ea);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            body_abi_stack_effect(*target.abi, &words)) {
            *known = true;
            return words;
        }
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            target.abi->generated && !target.label_only &&
            target.abi->cleanup == abi::CleanupOwner::Caller) {
            *known = true;
            return 0;
        }
    }
    return 0;
}

// Declared stack-argument count of a resolved call target. Used by the token
// pass to enforce the §3.3 invariant that no call's parameter area reaches
// into a protected Save token (a dual-use save/argument push fails closed).
u32 Lowerer::callee_declared_stack_slots(std::size_t call_index,
                                         bool* known) const {
    *known = false;
    if (call_index >= insns_.size()) return 0;
    const DecodedInsn& insn = insns_[call_index];
    if (insn.op != Op::Call) return 0;
    const auto abi_slots = [&](const abi::BodyAbiResolution& abi,
                               u32* slots) -> bool {
        u32 unused = 0;
        if (body_abi_stack_effect(abi, &unused)) {
            *slots = callee_stack_slots(abi);
            return true;
        }
        if (abi.generated && abi.cleanup == abi::CleanupOwner::Caller) {
            *slots = callee_stack_slots(abi);
            return true;
        }
        return false;
    };
    const auto contract_slots = [&](const EmitImportContract& contract,
                                    u32* slots) -> bool {
        u32 unused = 0;
        if (!import_contract_stack_effect(contract, &unused)) return false;
        *slots = contract.stack_slots;
        return true;
    };
    u32 slots = 0;
    if (insn.branch == BranchKind::Direct && insn.branch_target) {
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            abi_slots(*target.abi, &slots)) {
            *known = true;
            return slots;
        }
        if (target.kind == TargetKind::Import) {
            const EmitImportContract* contract =
                find_import_contract(target.slot_ea);
            if (contract != nullptr &&
                contract_slots(*contract, &slots)) {
                *known = true;
                return slots;
            }
        }
        return 0;
    }
    if (const IndirectOverride* ov = find_indirect_override(insn.ea);
        ov != nullptr && ov->cleanup == abi::CleanupOwner::Callee) {
        *known = true;
        return static_cast<u32>(ov->stack_args);
    }
    if (call_index >= target_resolutions_.size()) return 0;
    const TargetResolutionInfo& resolution = target_resolutions_[call_index];
    if (resolution.resolution == TargetResolution::Import) {
        const guest_ea slot =
            resolution.has_slot ? resolution.slot_ea : resolution.resolved_ea;
        const EmitImportContract* contract = find_import_contract(slot);
        if (contract != nullptr && contract_slots(*contract, &slots)) {
            *known = true;
            return slots;
        }
    } else if (resolution.resolution ==
               TargetResolution::GroupFunction) {
        const TargetInfo target = resolve_target(resolution.resolved_ea);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            abi_slots(*target.abi, &slots)) {
            *known = true;
            return slots;
        }
    }
    return 0;
}

void Lowerer::pair_shrink_wrapped_callee_saves() {
    if (insns_.empty() || blocks_.empty()) return;
    const std::size_t nb = blocks_.size();
    const auto is_callee_saved_gpr = [](u8 reg) {
        return reg == 3 || reg == 6 || reg == 7;
    };
    const auto is_plain_r32_push_local = [](const DecodedInsn& insn,
                                            u8* reg_out) {
        if (insn.op != Op::Push || insn.operand_count != 1) return false;
        const Operand& op = insn.operands[0];
        if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32) {
            return false;
        }
        if (reg_out != nullptr) *reg_out = op.reg.index;
        return true;
    };

    struct ShrinkSlot {
        bool valid = false;
        std::size_t push_index = kNpos;
        u8 reg = 0xFF;
        bool operator==(const ShrinkSlot& o) const {
            if (valid != o.valid) return false;
            if (!valid) return true;
            return push_index == o.push_index && reg == o.reg;
        }
        bool operator!=(const ShrinkSlot& o) const { return !(*this == o); }
    };

    std::vector<bool> visited(nb, false);
    std::vector<std::vector<ShrinkSlot>> in_stacks(nb);
    std::vector<std::vector<ShrinkSlot>> out_stacks(nb);
    std::vector<std::size_t> pop_to_push(insns_.size(), kNpos);

    auto transfer_block = [&](std::size_t b,
                              const std::vector<ShrinkSlot>& in_s,
                              bool record) -> std::vector<ShrinkSlot> {
        std::vector<ShrinkSlot> s = in_s;
        std::size_t in_prefix = in_s.size();
        std::size_t tentative_top_words = 0;
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            if (states_[i].structural || states_[i].structural_noop) {
                std::size_t add_words = 0;
                if (states_[i].structural && states_[i].clears_pending &&
                    plain_add_esp_cleanup_delta(insns_[i], &add_words)) {
                    if (tentative_top_words > 0) {
                        const std::size_t skip =
                            std::min(add_words, tentative_top_words);
                        tentative_top_words -= skip;
                        add_words -= skip;
                    }
                    if (add_words > 0) {
                        if (add_words <= s.size()) {
                            s.resize(s.size() - add_words);
                        } else {
                            s.clear();
                            tentative_top_words = 0;
                        }
                    }
                }
                continue;
            }
            if (states_[i].manual_pre) {
                s.clear();
                tentative_top_words = 0;
                continue;
            }
            const DecodedInsn& insn = insns_[i];
            u8 reg = 0xFF;
            if (is_plain_r32_push_local(insn, &reg)) {
                tentative_top_words = 0;
                if (is_callee_saved_gpr(reg)) {
                    s.push_back(ShrinkSlot{true, i, reg});
                } else {
                    s.push_back(ShrinkSlot{false, i, 0xFF});
                }
                continue;
            }
            if (insn.op == Op::Push) {
                tentative_top_words = 0;
                s.push_back(ShrinkSlot{false, i, 0xFF});
                continue;
            }
            if (is_plain_r32_pop(insn, &reg) && is_callee_saved_gpr(reg)) {
                if (!s.empty() && s.back().valid && s.back().reg == reg) {
                    if (record) pop_to_push[i] = s.back().push_index;
                    s.pop_back();
                } else {
                    if (record) pop_to_push[i] = kNpos;
                    if (!s.empty()) {
                        s.pop_back();
                    } else {
                        s.clear();
                    }
                }
                continue;
            }
            if (insn.op == Op::Pop) {
                if (!s.empty()) {
                    s.pop_back();
                } else {
                    s.clear();
                }
                continue;
            }
            if (insn.op == Op::Call) {
                bool known = false;
                const u32 words = callee_stack_effect(i, &known);
                if (known) {
                    bool ok = words <= s.size();
                    if (ok) {
                        for (u32 k = 0; k < words; ++k) {
                            if (s[s.size() - 1 - k].valid) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    if (words <= s.size()) {
                        s.resize(s.size() - words);
                    } else {
                        s.clear();
                    }
                } else {
                    bool followed_by_add_esp = false;
                    for (std::size_t k = i + 1; k < blocks_[b].end; ++k) {
                        std::size_t next_add_words = 0;
                        if (plain_add_esp_cleanup_delta(insns_[k],
                                                        &next_add_words) &&
                            next_add_words > 0) {
                            followed_by_add_esp = true;
                            break;
                        }
                        if (states_[k].structural ||
                            states_[k].structural_noop) {
                            continue;
                        }
                        if (insns_[k].op == Op::Call ||
                            insns_[k].op == Op::Push ||
                            insns_[k].op == Op::Pop) {
                            break;
                        }
                    }
                    if (!followed_by_add_esp) {
                        if (const IndirectOverride* ov =
                                find_indirect_override(insn.ea);
                            ov != nullptr) {
                            if (ov->stack_args <= s.size()) {
                                s.resize(s.size() - ov->stack_args);
                                tentative_top_words += ov->stack_args;
                            } else {
                                s.clear();
                                tentative_top_words = 0;
                            }
                        } else {
                            std::size_t unconsumed_pushes = 0;
                            while (unconsumed_pushes < s.size() &&
                                   !s[s.size() - 1 - unconsumed_pushes].valid) {
                                ++unconsumed_pushes;
                            }
                            if (unconsumed_pushes == s.size()) {
                                s.clear();
                                tentative_top_words = 0;
                                continue;
                            }
                            auto try_infer = [&](std::size_t count,
                                                 IndirectPlan* out_plan) {
                                std::vector<PendingRef> temp_pending;
                                temp_pending.reserve(count);
                                for (std::size_t k = 0; k < count; ++k) {
                                    PendingRef ref;
                                    ref.kind = PendingRef::Kind::Push;
                                    ref.push_index =
                                        s[s.size() - count + k].push_index;
                                    temp_pending.push_back(ref);
                                }
                                const std::size_t saved_incompat =
                                    result_.incompatible.size();
                                const std::size_t saved_override_errors =
                                    result_.override_errors.size();
                                const bool has_saved_plan =
                                    i < indirect_plans_.size();
                                const IndirectPlan saved_plan =
                                    has_saved_plan ? indirect_plans_[i]
                                                   : IndirectPlan{};
                                infer_indirect_call(i, b, temp_pending, false,
                                                    count, out_plan);
                                result_.incompatible.resize(saved_incompat);
                                result_.override_errors.resize(
                                    saved_override_errors);
                                if (has_saved_plan)
                                    indirect_plans_[i] = saved_plan;
                            };
                            IndirectPlan plan;
                            std::size_t tried_count = unconsumed_pushes;
                            try_infer(tried_count, &plan);
                            auto plan_ok = [&](const IndirectPlan& p,
                                               std::size_t limit) {
                                const bool auto_inferred =
                                    !p.has_override &&
                                    p.status == IndirectStatus::AutoInferred &&
                                    p.abi_source ==
                                        TargetAbiSource::CallSiteInfer;
                                const bool auto_override =
                                    p.has_override &&
                                    p.status == IndirectStatus::AutoOverride;
                                return p.live &&
                                       (auto_inferred || auto_override) &&
                                       p.stack_args <= limit;
                            };
                            const std::size_t local_count =
                                s.size() > in_prefix ? s.size() - in_prefix : 0;
                            if (!plan_ok(plan, tried_count) &&
                                unconsumed_pushes < local_count) {
                                IndirectPlan full_plan;
                                try_infer(local_count, &full_plan);
                                if (plan_ok(full_plan, local_count)) {
                                    plan = full_plan;
                                    tried_count = local_count;
                                }
                            }
                            if (plan_ok(plan, tried_count)) {
                                s.resize(s.size() - plan.stack_args);
                                if (s.size() < in_prefix) in_prefix = s.size();
                                tentative_top_words += plan.stack_args;
                            } else {
                                s.clear();
                                in_prefix = 0;
                                tentative_top_words = 0;
                            }
                        }
                    }
                }
                continue;
            }
            std::size_t add_words = 0;
            if (plain_add_esp_cleanup_delta(insn, &add_words)) {
                if (tentative_top_words > 0) {
                    const std::size_t skip =
                        std::min(add_words, tentative_top_words);
                    tentative_top_words -= skip;
                    add_words -= skip;
                    if (add_words == 0) continue;
                }
                if (add_words <= s.size()) {
                    s.resize(s.size() - add_words);
                } else {
                    s.clear();
                    tentative_top_words = 0;
                }
                continue;
            }
            if (insn.op == Op::Leave ||
                (insn.op == Op::Sub && insn.operand_count >= 1 &&
                 insn.operands[0].kind == OperandKind::Reg &&
                 insn.operands[0].reg.cls == RegClass::Gpr32 &&
                 insn.operands[0].reg.index == 4) ||
                is_mov_esp_ebp(insn) || is_lea_esp_ebp_neg(insn)) {
                s.clear();
                in_prefix = 0;
                tentative_top_words = 0;
            }
        }
        return s;
    };

    std::vector<std::vector<std::size_t>> preds(nb);
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        for (const std::size_t s : blocks_[b].succ) {
            if (s < nb && blocks_[s].reachable) preds[s].push_back(b);
        }
    }

    std::vector<std::size_t> work;
    if (entry_block_ < nb && blocks_[entry_block_].reachable) {
        work.push_back(entry_block_);
    }
    std::size_t steps = 0;
    const std::size_t kMaxSteps = nb * 16 + 1024;
    while (!work.empty() && steps < kMaxSteps) {
        ++steps;
        const std::size_t b = work.back();
        work.pop_back();
        if (b >= nb || !blocks_[b].reachable) continue;
        std::vector<ShrinkSlot> joined;
        if (b != entry_block_) {
            bool first = true;
            for (const std::size_t p : preds[b]) {
                if (p >= nb || !blocks_[p].reachable || !visited[p]) continue;
                if (first) {
                    joined = out_stacks[p];
                    first = false;
                } else if (joined.size() != out_stacks[p].size()) {
                    joined.clear();
                    break;
                } else {
                    for (std::size_t k = 0; k < joined.size(); ++k) {
                        if (joined[k] != out_stacks[p][k]) {
                            joined[k] = ShrinkSlot{false, kNpos, 0xFF};
                        }
                    }
                }
            }
            if (first) continue;
        }
        const bool first_visit = !visited[b];
        if (!first_visit && in_stacks[b] == joined) continue;
        visited[b] = true;
        in_stacks[b] = std::move(joined);
        std::vector<ShrinkSlot> out_s = transfer_block(b, in_stacks[b], false);
        if (first_visit || out_stacks[b] != out_s) {
            out_stacks[b] = std::move(out_s);
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ < nb && blocks_[succ].reachable) {
                    work.push_back(succ);
                }
            }
        }
    }

    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable || !visited[b]) continue;
        transfer_block(b, in_stacks[b], true);
    }

    std::vector<bool> push_bad(insns_.size(), false);
    std::vector<std::size_t> valid_pops;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const std::size_t p = pop_to_push[i];
        if (p == kNpos) continue;
        u8 reg = 0xFF;
        if (!is_plain_r32_pop(insns_[i], &reg) || !is_callee_saved_gpr(reg) ||
            !register_dead_after(i, reg)) {
            push_bad[p] = true;
            continue;
        }
        valid_pops.push_back(i);
    }
    for (const std::size_t i : valid_pops) {
        const std::size_t p = pop_to_push[i];
        if (p >= insns_.size() || push_bad[p]) continue;
        if (insn_block_[p] == insn_block_[i]) continue;
        u8 reg = 0xFF;
        is_plain_r32_pop(insns_[i], &reg);
        states_[p].structural = true;
        states_[i].structural = true;
        states_[i].save_pop = true;
        states_[i].save_pop_reg = reg;
    }
}

// F-class save-pair recovery (§3): a per-candidate forward token-stack proof
// at the end of structural_analysis(). Existing prologue/epilogue recognition
// is kept untouched; this pass only marks still-non-structural ebx/esi/edi
// push/pop pairs that can be proven to protect the function-entry register
// value across every path to a normal exit.
void Lowerer::recover_save_pairs_by_token() {
    if (insns_.empty() || blocks_.empty()) return;
    const u8 kSaveRegMask = static_cast<u8>((1u << 3) | (1u << 6) | (1u << 7));
    // Resolve indirect call targets for the stack-effect lookup below. The
    // normal pipeline call after check_instruction() runs again so existing
    // target-resolution consumers keep their exact post-check state.
    analyze_indirect_targets();

    // Local call-site inference in the token pass below reads the
    // target-register must-def map that analyze_indirect_calls() normally
    // builds. Fill it temporarily and restore the old contents on every exit
    // so pair_shrink_wrapped_callee_saves() (which runs right after this pass)
    // keeps its existing inputs.
    const std::vector<u8> saved_call_target_def_before =
        call_target_def_before_;
    struct CallTargetDefRestore {
        std::vector<u8>& slot;
        const std::vector<u8>& saved;
        CallTargetDefRestore(std::vector<u8>& s,
                             const std::vector<u8>& v)
            : slot(s), saved(v) {}
        ~CallTargetDefRestore() { slot = saved; }
    } call_target_def_restore(call_target_def_before_,
                              saved_call_target_def_before);
    analyze_call_target_definitions();

    // ---- Entry(r) per instruction: forward may dataflow over blocks. ----
    std::vector<u8> entry_before(insns_.size(), 0);
    {
        const std::size_t nb = blocks_.size();
        std::vector<u8> block_in(nb, 0);
        std::vector<u8> block_out(nb, 0);
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            block_in[b] = kSaveRegMask;
            block_out[b] = kSaveRegMask;
        }
        bool changed = true;
        bool converged = false;
        const std::size_t limit = nb * 4u + 16u;
        std::size_t iterations = 0;
        while (changed && iterations++ < limit) {
            changed = false;
            for (std::size_t b = 0; b < nb; ++b) {
                if (!blocks_[b].reachable) continue;
                u8 in = 0;
                if (b == entry_block_) {
                    in = kSaveRegMask;
                } else {
                    bool any = false;
                    u8 value = kSaveRegMask;
                    for (const std::size_t pred : block_preds_[b]) {
                        if (pred >= nb || !blocks_[pred].reachable) continue;
                        any = true;
                        value = static_cast<u8>(value & block_out[pred]);
                    }
                    in = any ? value : 0;
                }
                if (in != block_in[b]) {
                    block_in[b] = in;
                    changed = true;
                }
                u8 cur = block_in[b];
                for (std::size_t i = blocks_[b].begin;
                     i < blocks_[b].end; ++i) {
                    entry_before[i] = cur;
                    if (!states_[i].structural_noop) {
                        cur = static_cast<u8>(
                            cur & ~insns_[i].gpr_write_mask);
                    }
                    // A structurally proven save_pop restores the register's
                    // function-entry value (the push/pop proof is the only
                    // source of this fact; an arbitrary pop is still a plain
                    // write).
                    if (states_[i].save_pop && states_[i].save_pop_reg < 8) {
                        cur = static_cast<u8>(
                            cur | gpr_bit(states_[i].save_pop_reg));
                    }
                }
                cur = static_cast<u8>(cur & kSaveRegMask);
                if (cur != block_out[b]) {
                    block_out[b] = cur;
                    changed = true;
                }
            }
        }
        if (iterations >= limit && changed) {
            // Fixed point did not converge: fail closed for the whole pass.
            return;
        }
        converged = !changed;
        (void)converged;
    }

    struct Candidate {
        std::size_t push = kNpos;
        u8 reg = 0;
    };
    std::vector<Candidate> candidates;
    for (std::size_t p = 0; p < insns_.size(); ++p) {
        // A callee-saved save push may feed more than one epilogue pop (one
        // per exit path). mark_save_pairs() marks the push and the first pop
        // it proves, and prologue recognition marks saves structural without
        // setting save_push, so re-validate every recoverable save push here
        // to recover the remaining exits with the same forward token proof.
        u8 reg = 0;
        if (!is_recoverable_save_push(insns_[p], &reg)) continue;
        if ((entry_before[p] & gpr_bit(reg)) == 0) continue;
        const std::size_t block = block_of_insn(p);
        if (block == kNpos || block >= blocks_.size() ||
            !blocks_[block].reachable) {
            continue;
        }
        candidates.push_back(Candidate{p, reg});
    }
    if (candidates.empty()) return;

    std::vector<bool> active(insns_.size(), false);
    for (const Candidate& candidate : candidates) {
        active[candidate.push] = true;
    }

    // ---- ESP relative to EBP at each instruction (framed functions). ----
    std::vector<char> ebp_esp_known(insns_.size(), 0);
    std::vector<std::int64_t> ebp_esp_offset(insns_.size(), 0);
    if (frame_recognized() && in_.facts != nullptr &&
        (in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
         in_.facts->frame == abi::BodyFrameKind::EhEbp)) {
        const std::size_t nb = blocks_.size();
        std::vector<char> in_seen(nb, 0);
        std::vector<char> in_known(nb, 0);
        std::vector<std::int64_t> in_value(nb, 0);
        std::vector<char> queued(nb, 0);
        std::vector<std::size_t> work;
        if (entry_block_ != kNpos && entry_block_ < nb) {
            in_seen[entry_block_] = 1;
            in_known[entry_block_] = 0;
            queued[entry_block_] = 1;
            work.push_back(entry_block_);
        }
        const auto step_delta = [&](std::size_t i, bool& known,
                                    std::int64_t& value) {
            const DecodedInsn& insn = insns_[i];
            if (is_unmodeled_stack_effect(insn)) {
                known = false;
                return;
            }
            if (is_mov_ebp_esp(insn) || is_mov_esp_ebp(insn)) {
                known = true;
                value = 0;
                return;
            }
            if (is_lea_esp_ebp_neg(insn)) {
                known = true;
                value = insn.operands[1].mem.disp;
                return;
            }
            if (insn.op == Op::Leave) {
                known = false;
                return;
            }
            if (insn.op == Op::Push) {
                if (known) {
                    if (insn.operand_count == 1 &&
                        insn.operands[0].width_bits == 32) {
                        value -= 4;
                    } else {
                        known = false;
                    }
                }
                return;
            }
            if (insn.op == Op::Pop) {
                if (known) {
                    if (insn.operand_count == 1 &&
                        insn.operands[0].width_bits == 32) {
                        value += 4;
                    } else {
                        known = false;
                    }
                }
                if (insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32 &&
                    (insn.operands[0].reg.index == 4 ||
                     insn.operands[0].reg.index == 5)) {
                    known = false;
                }
                return;
            }
            if (insn.op == Op::Call) {
                bool call_known = false;
                const u32 call_words =
                    callee_stack_effect(i, &call_known);
                if (known && call_known) {
                    value += 4 * static_cast<std::int64_t>(call_words);
                } else {
                    known = false;
                }
                return;
            }
            if (is_sub_add_esp_imm(insn)) {
                std::int64_t delta = 0;
                if (known && esp_adjust_word_delta(insn, &delta)) {
                    value += 4 * delta;
                } else {
                    known = false;
                }
                return;
            }
            if (insn.op == Op::Ret || insn.op == Op::Jmp ||
                insn.op == Op::Jcc) {
                return;
            }
            if ((insn.gpr_write_mask &
                 (gpr_bit(4) | gpr_bit(5))) != 0) {
                known = false;
            }
        };
        while (!work.empty()) {
            const std::size_t b = work.back();
            work.pop_back();
            queued[b] = 0;
            bool known = in_known[b] != 0;
            std::int64_t value = in_value[b];
            for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                 ++i) {
                step_delta(i, known, value);
            }
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ >= nb || !blocks_[succ].reachable) continue;
                bool changed_in = false;
                if (!in_seen[succ]) {
                    in_seen[succ] = 1;
                    in_known[succ] = known ? 1 : 0;
                    in_value[succ] = value;
                    changed_in = true;
                } else if (in_known[succ] != 0) {
                    if (!known || in_value[succ] != value) {
                        in_known[succ] = 0;
                        changed_in = true;
                    }
                }
                if (changed_in && !queued[succ]) {
                    queued[succ] = 1;
                    work.push_back(succ);
                }
            }
        }
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable || !in_seen[b]) continue;
            bool known = in_known[b] != 0;
            std::int64_t value = in_value[b];
            for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                 ++i) {
                ebp_esp_known[i] = known ? 1 : 0;
                ebp_esp_offset[i] = value;
                step_delta(i, known, value);
            }
        }
    }

    struct SimState {
        bool restored = false;
        std::int64_t d = 0;
        // {register, was a non-structural candidate before this pass}
        std::vector<std::pair<u8, bool>> toks;
        bool clobbered = false;
        bool post_restore_written = false;
        // An unknown-cleanup call consumed pending words above the candidate
        // while the candidate register had not yet been rewritten as scratch.
        // The save proof then relies on the register being written between
        // that call and the restore pop (see the restore-pop check below).
        bool relaxed_call = false;
        // False once a save token is pushed above unprotected pending words.
        // The synthetic pending used by the local call-site inference assumes
        // the simple order (save-like tokens below, pending words above).
        bool pending_order_simple = true;
    };
    const auto state_eq = [](const SimState& a, const SimState& b) {
        return a.restored == b.restored && a.d == b.d &&
               a.toks == b.toks && a.clobbered == b.clobbered &&
               a.post_restore_written == b.post_restore_written &&
               a.relaxed_call == b.relaxed_call &&
               a.pending_order_simple == b.pending_order_simple;
    };
    // Join two incoming states for the same instruction. The token stack,
    // pending depth and restored bit must agree exactly: they determine how a
    // later pop is resolved. `clobbered` is a may property (true when any
    // incoming path has overwritten the candidate since its push), and
    // `post_restore_written` is a must property (true only when every
    // incoming path has overwritten the register after its restore). The
    // previous exact equality rejected valid joins where only these two
    // monotone flags differed between a branch that reached the join before
    // the first clobber and one that had already executed it.
    const auto join_state = [](SimState& into, const SimState& other) {
        if (into.restored != other.restored || into.d != other.d ||
            into.toks != other.toks) {
            return false;
        }
        into.clobbered = into.clobbered || other.clobbered;
        into.post_restore_written =
            into.post_restore_written && other.post_restore_written;
        into.relaxed_call = into.relaxed_call || other.relaxed_call;
        into.pending_order_simple =
            into.pending_order_simple && other.pending_order_simple;
        return true;
    };

    const std::size_t max_stack_words = 100000;
    const std::size_t budget_limit =
        64u * blocks_.size() + 4096u;

    // Validate one active candidate; returns true and fills q_out when every
    // reachable path restores r at a matching pop and reaches a normal exit.
    const auto validate = [&](const Candidate& candidate,
                              std::set<std::size_t>* q_out) -> bool {
        const std::size_t p = candidate.push;
        const u8 reg = candidate.reg;
        const u8 reg_bit = gpr_bit(reg);
        const bool cand_ebp_known =
            frame_recognized() && ebp_esp_known[p] != 0;
        const std::int64_t cand_ebp_off =
            cand_ebp_known ? ebp_esp_offset[p] - 4 : 0;

        const auto push_is_token =
            [&](std::size_t idx, u8* out_reg) -> bool {
            u8 preg = 0;
            if (!is_recoverable_save_push(insns_[idx], &preg)) return false;
            if ((entry_before[idx] & gpr_bit(preg)) == 0) return false;
            if (states_[idx].structural || active[idx]) {
                if (out_reg != nullptr) *out_reg = preg;
                return true;
            }
            return false;
        };

        const auto memory_write_clobbers =
            [&](const DecodedInsn& insn, const SimState& st) -> bool {
            for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                const Operand& operand = insn.operands[oi];
                if (operand.kind != OperandKind::Mem || !operand.write) {
                    continue;
                }
                const MemOperand& mem = operand.mem;
                const bool base_esp =
                    mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                    mem.base.index == 4;
                const bool base_ebp =
                    mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                    mem.base.index == 5;
                const bool index_esp =
                    mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                    mem.index.index == 4;
                const bool index_ebp =
                    mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                    mem.index.index == 5;
                if (!base_esp && !base_ebp && !index_esp && !index_ebp) {
                    // Absolute / non-stack-base memory cannot be tied to the
                    // candidate slot; stay conservative on stack-relative
                    // operands only (the existing ESP-relative lowering is
                    // already manual-independent of this pass).
                    continue;
                }
                if (is_fsgs_segment(mem.segment) ||
                    is_fsgs_segment(insn.seg_override)) {
                    return true;
                }
                if (mem.address_width_bits != 32 || mem.has_index) {
                    return true;
                }
                const std::int64_t width_bits =
                    operand.width_bits == 0
                        ? 32
                        : static_cast<std::int64_t>(operand.width_bits);
                const std::int64_t width_bytes = (width_bits + 7) / 8;
                if (width_bytes <= 0) return true;
                const std::int64_t low =
                    mem.has_disp ? mem.disp : 0;
                const std::int64_t high = low + width_bytes;
                if (base_esp) {
                    const std::int64_t protected_low =
                        4 * st.d;
                    const std::int64_t protected_high =
                        4 * (st.d +
                             static_cast<std::int64_t>(st.toks.size()) +
                             1);
                    if (low < protected_high && high > protected_low) {
                        return true;
                    }
                } else if (base_ebp) {
                    if (frame_recognized()) {
                        if (!cand_ebp_known) return true;
                        const std::int64_t protected_low =
                            cand_ebp_off -
                            4 * static_cast<std::int64_t>(st.toks.size());
                        const std::int64_t protected_high =
                            cand_ebp_off + 4;
                        if (low < protected_high && high > protected_low) {
                            return true;
                        }
                    }
                } else {
                    return true;
                }
            }
            return false;
        };

        const auto transfer = [&](std::size_t idx, SimState& st) -> bool {
            const DecodedInsn& insn = insns_[idx];
            if (is_unmodeled_stack_effect(insn)) return false;
            // Exact 32-bit `lea esp, [esp]` (MSVC 3-byte padding) is a
            // stack-neutral no-op. Any displacement/index/other base stays on
            // the unmodeled ESP-write rejection path below.
            if (is_lea_esp_esp(insn)) return true;
            if (st.restored) {
                if (states_[idx].structural_noop) return true;
                if (!(states_[idx].structural && !states_[idx].save_pop) &&
                    (insn.gpr_read_mask & reg_bit) != 0 &&
                    !st.post_restore_written) {
                    return false;
                }
                if ((insn.gpr_write_mask & reg_bit) != 0) {
                    st.post_restore_written = true;
                }
                return true;
            }
            if (memory_write_clobbers(insn, st)) return false;
            if (insn.op == Op::Push) {
                u8 preg = 0;
                if (push_is_token(idx, &preg)) {
                    if (st.d > 0) st.pending_order_simple = false;
                    st.toks.push_back(
                        {preg, active[idx] && !states_[idx].structural});
                } else {
                    if (insn.operand_count != 1 ||
                        insn.operands[0].width_bits != 32) {
                        return false;
                    }
                    st.d += 1;
                    if (st.d > static_cast<std::int64_t>(max_stack_words)) {
                        return false;
                    }
                }
            } else if (insn.op == Op::Pop) {
                u8 preg = 0;
                if (!is_recoverable_save_pop(insn, &preg)) return false;
                if (st.d > 0) {
                    st.d -= 1;
                    if (preg == reg) st.clobbered = true;
                } else if (!st.toks.empty()) {
                    if (st.toks.back().first != preg) return false;
                    st.toks.pop_back();
                    if (preg == reg) st.clobbered = true;
                } else {
                    if (preg != reg) return false;
                    // A candidate that leaned on the relaxed unknown-call
                    // rule below must rewrite r between that call and this
                    // restore; otherwise the push is indistinguishable from
                    // an entry-value argument slot that a caller-cleanup pop
                    // merely discards. Candidates whose calls all had known
                    // effects keep the existing unclobbered-restore rule.
                    if (st.relaxed_call && !st.clobbered) return false;
                    st.restored = true;
                    st.d = 0;
                    st.toks.clear();
                    st.clobbered = true;
                    st.post_restore_written = false;
                    if (q_out != nullptr) q_out->insert(idx);
                    return true;
                }
            } else if (insn.op == Op::Call) {
                bool known = false;
                const u32 words = callee_stack_effect(idx, &known);
                bool slots_known = false;
                const u32 declared_slots =
                    callee_declared_stack_slots(idx, &slots_known);
                if (slots_known &&
                    static_cast<std::int64_t>(declared_slots) > st.d) {
                    // Verified variadic minimum fixed arity: when the call
                    // satisfies evaluate_call_gate()'s varargs_prefix contract
                    // and the pending order is simple (no save token interleaved
                    // above unprotected args), trailing declared slots beyond
                    // st.d are optional variadic home slots that the emitter
                    // zero-fills and do not reach into protected Save tokens.
                    bool varargs_prefix_ok = false;
                    if (st.pending_order_simple &&
                        insn.branch == BranchKind::Direct &&
                        insn.branch_target.has_value()) {
                        const TargetInfo tinfo =
                            resolve_target(*insn.branch_target);
                        if (tinfo.kind == TargetKind::Typed &&
                            tinfo.abi != nullptr &&
                            call_gate_reliable(*tinfo.abi)) {
                            const abi::BodyAbiResolution& abi = *tinfo.abi;
                            const u32 min_fixed = abi.varargs_min_fixed_slots;
                            if (min_fixed != 0 && min_fixed < declared_slots &&
                                st.d >= static_cast<std::int64_t>(min_fixed) &&
                                abi.cleanup == abi::CleanupOwner::Caller &&
                                abi.ret_imm_bytes == 0 && abi.ret_imm_unique &&
                                !abi.no_ret && !abi.st0 &&
                                abi.st0_inputs == 0) {
                                const std::vector<u32> offsets =
                                    callee_stack_offsets(abi);
                                bool contiguous =
                                    offsets.size() == declared_slots;
                                for (std::size_t k = 0;
                                     contiguous && k < offsets.size(); ++k) {
                                    if (offsets[k] !=
                                        static_cast<u32>(k) * 4u) {
                                        contiguous = false;
                                    }
                                }
                                varargs_prefix_ok = contiguous;
                            }
                        }
                    }
                    if (!varargs_prefix_ok) {
                        // Do not turn a call that the old pending model could
                        // satisfy into a newly missing-argument call by
                        // dropping save pushes from its pending stack (a
                        // dual-use slot).
                        std::int64_t old_extra = 1;
                        for (const auto& token : st.toks) {
                            if (token.second) ++old_extra;
                        }
                        if (static_cast<std::int64_t>(declared_slots) ==
                            st.d + old_extra) {
                            return false;
                        }
                    }
                }
                if (known) {
                    if (static_cast<std::int64_t>(words) > st.d) {
                        return false;
                    }
                    st.d -= words;
                } else {
                    // Unknown cleanup (§3.5): only when the candidate is not
                    // on top. The unprotected words above it are this call's
                    // argument area and are consumed here.
                    //
                    // Before falling back to the pessimistic unknown-call
                    // rules, locally reuse the existing call-site inference:
                    // a live signature whose stack argument window equals the
                    // pending depth d cannot consume a save token. The
                    // synthetic pending mirrors the token model (save-like
                    // placeholders below, d non-save placeholders above).
                    bool call_site_args_exact = false;
                    if (st.pending_order_simple && (st.d == 0 || !st.clobbered) &&
                        find_indirect_override(insn.ea) == nullptr &&
                        insn.branch != BranchKind::Direct &&
                        insn.branch != BranchKind::None &&
                        (idx >= target_resolutions_.size() ||
                         target_resolutions_[idx].resolution ==
                             TargetResolution::Unresolved ||
                         target_resolutions_[idx].resolution ==
                             TargetResolution::NotAttempted)) {
                        std::string target_expr;
                        std::string target_kind_text;
                        std::string target_detail;
                        bool has_abs_target = false;
                        guest_ea abs_target = 0;
                        const std::size_t call_block = block_of_insn(idx);
                        if (call_block != kNpos &&
                            call_block < blocks_.size() &&
                            indirect_target_ok(insn, &target_expr,
                                               &target_kind_text,
                                               &target_detail,
                                               &has_abs_target, &abs_target)) {
                            std::vector<PendingRef> synthetic;
                            synthetic.reserve(
                                st.toks.size() +
                                static_cast<std::size_t>(st.d));
                            for (std::size_t k = 0; k < st.toks.size(); ++k) {
                                PendingRef ref;
                                ref.kind = PendingRef::Kind::Reserve;
                                ref.save_like = true;
                                synthetic.push_back(ref);
                            }
                            for (std::int64_t k = 0; k < st.d; ++k) {
                                PendingRef ref;
                                ref.kind = PendingRef::Kind::Reserve;
                                synthetic.push_back(ref);
                            }
                            const CallSiteSignature sig =
                                infer_call_site_signature(
                                    idx, call_block, synthetic, false, false,
                                    has_abs_target, abs_target);
                            call_site_args_exact =
                                sig.ok &&
                                static_cast<std::int64_t>(sig.stack_args) ==
                                    st.d;
                        }
                    }
                    if (st.d == 0) {
                        // H2: allow only a direct, resolved Typed target with
                        // a generated ABI declaring zero stack/register
                        // arguments, zero stack offsets and zero ret_imm,
                        // whose cleanup is Unknown. Anything else (indirect
                        // calls, callee/unknown shapes, stack/register args)
                        // remains fail-closed.
                        bool direct_zero_unknown = false;
                        if (insn.branch == BranchKind::Direct &&
                            insn.branch_target) {
                            const TargetInfo target =
                                resolve_target(*insn.branch_target);
                            const abi::BodyAbiResolution* abi = target.abi;
                            direct_zero_unknown =
                                target.kind == TargetKind::Typed &&
                                abi != nullptr && abi->generated &&
                                abi->cleanup == abi::CleanupOwner::Unknown &&
                                abi->ret_imm_bytes == 0 &&
                                abi->stack_params.empty() &&
                                abi->stack_offsets.empty() && !abi->ecx &&
                                !abi->edx && !abi->eax && !abi->ebx &&
                                !abi->esi && !abi->edi &&
                                resolution_st0_inputs(*abi) == 0;
                        }
                        if (!call_site_args_exact) {
                            if (!direct_zero_unknown) return false;
                            if (!st.clobbered) return false;
                        }
                    } else if (!st.clobbered && !call_site_args_exact) {
                        st.relaxed_call = true;
                    }
                    // Whether r has already been rewritten as scratch is
                    // deliberately NOT required at the call: the register
                    // can legitimately be overwritten only with the call
                    // result, stored after the call returns (the MSVC
                    // frameless shape `push esi; ...; call eax;
                    // mov esi, eax; ...; pop esi`). Condition 3 above still
                    // requires a write to r between the call and its restore
                    // pop for candidates that relied on this relaxation, so
                    // a never-rewritten entry-value argument push stays
                    // rejected.
                    bool followed_by_add_esp = false;
                    const std::size_t blk = insn_block_[idx];
                    if (blk < blocks_.size()) {
                        for (std::size_t k = idx + 1; k < blocks_[blk].end;
                             ++k) {
                            const DecodedInsn& next = insns_[k];
                            std::size_t add_words = 0;
                            if (plain_add_esp_cleanup_delta(next,
                                                            &add_words) &&
                                add_words > 0) {
                                followed_by_add_esp = true;
                                break;
                            }
                            if (states_[k].structural ||
                                states_[k].structural_noop) {
                                continue;
                            }
                            if (next.op == Op::Call || next.op == Op::Push ||
                                next.op == Op::Pop || next.op == Op::Jmp ||
                                next.op == Op::Jcc || next.op == Op::Ret ||
                                next.op == Op::Leave ||
                                next.branch != BranchKind::None ||
                                (next.visible_gpr_write_mask & gpr_bit(4)) !=
                                    0) {
                                break;
                            }
                        }
                    }
                    if (!followed_by_add_esp) st.d = 0;
                }
                if (!states_[idx].structural_noop &&
                    (insn.gpr_write_mask & reg_bit) != 0) {
                    st.clobbered = true;
                }
                return true;
            } else if (insn.op == Op::Leave ||
                       is_mov_esp_ebp(insn) || is_lea_esp_ebp_neg(insn) ||
                       is_mov_ebp_esp(insn) || insn.op == Op::Ret) {
                return false;
            } else if (is_sub_add_esp_imm(insn)) {
                std::int64_t delta = 0;
                if (!esp_adjust_word_delta(insn, &delta)) return false;
                st.d -= delta;
                if (st.d < 0 ||
                    st.d > static_cast<std::int64_t>(max_stack_words)) {
                    return false;
                }
            } else {
                if ((insn.gpr_write_mask & gpr_bit(4)) != 0) {
                    return false;
                }
                if ((insn.gpr_write_mask & gpr_bit(5)) != 0) {
                    return false;
                }
            }
            if (!states_[idx].structural_noop &&
                (insn.gpr_write_mask & reg_bit) != 0) {
                st.clobbered = true;
            }
            return true;
        };

        struct WorkItem {
            std::size_t index = kNpos;
            SimState state;
        };
        std::vector<WorkItem> work;
        std::size_t budget = budget_limit;
        const auto push_work = [&](std::size_t idx,
                                   const SimState& st) -> bool {
            if (idx >= insns_.size() || budget == 0) return false;
            work.push_back(WorkItem{idx, st});
            return true;
        };
        const auto route = [&](std::size_t idx,
                               const SimState& st) -> bool {
            const std::size_t b = block_of_insn(idx);
            if (b == kNpos || b >= blocks_.size()) return false;
            const Block& block = blocks_[b];
            if (idx + 1 < block.end) {
                return push_work(idx + 1, st);
            }
            if (idx + 1 != block.end) return false;
            const DecodedInsn& insn = insns_[idx];
            switch (insn.flow) {
                case FlowClass::Return:
                    return st.restored;
                case FlowClass::Jump: {
                    if (insn.branch == BranchKind::Direct &&
                        insn.branch_target) {
                        const std::size_t tb =
                            block_for_start(*insn.branch_target);
                        if (tb != kNpos) {
                            return push_work(blocks_[tb].begin, st);
                        }
                    }
                    return st.restored;
                }
                case FlowClass::Conditional: {
                    if (insn.branch == BranchKind::Direct &&
                        insn.branch_target) {
                        const std::size_t tb =
                            block_for_start(*insn.branch_target);
                        if (tb != kNpos) {
                            if (!push_work(blocks_[tb].begin, st)) {
                                return false;
                            }
                        } else if (!st.restored) {
                            return false;
                        }
                    } else if (!st.restored) {
                        return false;
                    }
                    if (block.end < insns_.size() &&
                        insn.ea + insn.length == insns_[block.end].ea) {
                        const std::size_t fb = block_of_insn(block.end);
                        if (fb == kNpos) return false;
                        if (!push_work(blocks_[fb].begin, st)) return false;
                    } else if (!st.restored) {
                        return false;
                    }
                    return true;
                }
                case FlowClass::None:
                case FlowClass::Call: {
                    if (block.end < insns_.size() &&
                        insn.ea + insn.length == insns_[block.end].ea) {
                        const std::size_t fb = block_of_insn(block.end);
                        if (fb == kNpos) return false;
                        return push_work(blocks_[fb].begin, st);
                    }
                    // No successor: never silently succeed while Live.
                    return st.restored;
                }
                case FlowClass::Unsupported:
                    return st.restored;
                case FlowClass::Trap:
                    // int3 / rt::trap is a noreturn terminal: this path has no
                    // observable continuation that still needs the restored
                    // callee-saved value. A normal exit still has to restore
                    // on every other path (FlowClass::Return).
                    return true;
            }
            return false;
        };

        std::vector<char> seen(insns_.size(), 0);
        std::vector<SimState> in_state(insns_.size());
        SimState initial;
        if (!route(p, initial)) return false;
        while (!work.empty()) {
            if (budget == 0) return false;
            --budget;
            WorkItem item = std::move(work.back());
            work.pop_back();
            const std::size_t idx = item.index;
            if (seen[idx]) {
                SimState merged = in_state[idx];
                if (!join_state(merged, item.state)) return false;
                if (state_eq(merged, in_state[idx])) continue;
                // The may/must flags only move monotonically (clobbered
                // false->true, post_restore_written true->false); re-run this
                // instruction and its successors with the joined state.
                in_state[idx] = merged;
                item.state = merged;
            } else {
                seen[idx] = 1;
                in_state[idx] = item.state;
            }
            SimState out = std::move(item.state);
            if (!transfer(idx, out)) {
                return false;
            }
            if (!route(idx, out)) {
                return false;
            }
        }
        return q_out != nullptr && !q_out->empty();
    };

    // Fixed point: any candidate that fails the token proof is withdrawn; the
    // remaining candidates treat each other as protected Save tokens.
    std::vector<std::set<std::size_t>> candidate_qs(candidates.size());
    std::vector<char> active_slot(candidates.size(), 1);
    while (true) {
        bool changed = false;
        for (std::size_t ci = candidates.size(); ci-- > 0;) {
            if (!active_slot[ci]) continue;
            std::set<std::size_t> qs;
            const bool ok = validate(candidates[ci], &qs);
            bool conflict = false;
            if (ok) {
                for (const std::size_t q : qs) {
                    if (q >= states_.size()) {
                        conflict = true;
                        break;
                    }
                    if (states_[q].structural &&
                        !(states_[q].save_pop &&
                          states_[q].save_pop_reg == candidates[ci].reg)) {
                        conflict = true;
                        break;
                    }
                }
            }
            if (!ok || conflict) {
                active[candidates[ci].push] = false;
                active_slot[ci] = 0;
                candidate_qs[ci].clear();
                changed = true;
            } else {
                candidate_qs[ci] = std::move(qs);
            }
        }
        if (!changed) break;
    }
    for (std::size_t ci = 0; ci < candidates.size(); ++ci) {
        if (!active_slot[ci]) continue;
        const Candidate& candidate = candidates[ci];
        states_[candidate.push].structural = true;
        states_[candidate.push].save_push = true;
        states_[candidate.push].token_save_proven = true;
        for (const std::size_t q : candidate_qs[ci]) {
            states_[q].structural = true;
            states_[q].save_pop = true;
            states_[q].save_pop_reg = candidate.reg;
        }
    }
}

void Lowerer::mark_dominating_save_pops() {
    if (blocks_.empty() || entry_block_ == kNpos ||
        entry_block_ >= blocks_.size() || insns_.empty()) {
        return;
    }
    const std::size_t nb = blocks_.size();
    for (std::size_t p = 0; p < insns_.size(); ++p) {
        if (!states_[p].structural || !states_[p].save_push) continue;
        // The token pass recorded every restore pop it proved for this push;
        // an earlier same-register pop can still be a real pending pop (for
        // example the `push imm; pop r` loop counter at 0x00512273).
        if (states_[p].token_save_proven) continue;
        u8 reg = 0;
        if (!is_recoverable_save_push(insns_[p], &reg)) continue;
        const std::size_t pb = block_of_insn(p);
        if (pb == kNpos || pb == entry_block_ || pb >= nb ||
            !blocks_[pb].reachable) {
            continue;
        }
        // Blocks reachable from entry without executing p (the path graph
        // cuts through pb; any path entering pb executes its instructions
        // linearly before the terminator, including p).
        std::vector<bool> bypass(nb, false);
        std::vector<std::size_t> stack;
        bypass[entry_block_] = true;
        stack.push_back(entry_block_);
        while (!stack.empty()) {
            const std::size_t b = stack.back();
            stack.pop_back();
            if (b == pb) continue;
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ >= nb || !blocks_[succ].reachable ||
                    bypass[succ]) {
                    continue;
                }
                bypass[succ] = true;
                stack.push_back(succ);
            }
        }
        std::vector<bool> visited(insns_.size(), false);
        std::vector<std::size_t> work;
        if (p + 1 < blocks_[pb].end) {
            work.push_back(p + 1);
        } else {
            for (const std::size_t succ : blocks_[pb].succ) {
                if (succ < nb && blocks_[succ].reachable) {
                    work.push_back(blocks_[succ].begin);
                }
            }
        }
        while (!work.empty()) {
            const std::size_t idx = work.back();
            work.pop_back();
            if (idx >= insns_.size() || visited[idx]) continue;
            const std::size_t b = block_of_insn(idx);
            if (b == kNpos || b >= nb || !blocks_[b].reachable) continue;
            if (b != pb && bypass[b]) continue;
            visited[idx] = true;
            if (idx == p) continue;
            const DecodedInsn& insn = insns_[idx];
            u8 preg = 0;
            if (is_recoverable_save_pop(insn, &preg) && preg == reg) {
                if (!states_[idx].structural) {
                    states_[idx].structural = true;
                    states_[idx].save_pop = true;
                    states_[idx].save_pop_reg = reg;
                }
                continue;  // one restore ends this path
            }
            if (idx + 1 < blocks_[b].end) {
                work.push_back(idx + 1);
            } else {
                for (const std::size_t succ : blocks_[b].succ) {
                    if (succ < nb && blocks_[succ].reachable) {
                        work.push_back(blocks_[succ].begin);
                    }
                }
            }
        }
    }
}

// A `mov esp, [ebp - d]` in a block not forward-reachable from the entry block
// is an SEH handler's frame restore, not the function's normal frame write.
// Reachability here is the simple forward set over direct branches and
// fallthrough (`Block::succ`), exactly what compute_reachability() uses.
bool Lowerer::is_unreachable_frame_reset(std::size_t index) const {
    if (index >= insns_.size() || entry_block_ == kNpos ||
        entry_block_ >= blocks_.size() ||
        !is_mov_esp_from_ebp_disp(insns_[index])) {
        return false;
    }
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || block >= blocks_.size()) return false;
    std::vector<bool> reachable(blocks_.size(), false);
    std::vector<std::size_t> work;
    reachable[entry_block_] = true;
    work.push_back(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= reachable.size() || reachable[succ]) continue;
            reachable[succ] = true;
            work.push_back(succ);
        }
    }
    return !reachable[block];
}

bool Lowerer::is_reachable_frame_reset(std::size_t index) const {
    if (index >= insns_.size() ||
        !is_mov_esp_from_ebp_disp(insns_[index])) {
        return false;
    }
    const std::size_t block = block_of_insn(index);
    return block != kNpos && block < blocks_.size() &&
           blocks_[block].reachable;
}

const EmitEhTarget* Lowerer::find_eh_target(guest_ea ea) const {
    if (in_.index == nullptr) return nullptr;
    const auto& targets = in_.index->eh_targets;
    const auto it = std::lower_bound(
        targets.begin(), targets.end(), ea,
        [](const EmitEhTarget& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == targets.end() || it->ea != ea) return nullptr;
    return &*it;
}

EhTarget Lowerer::eh_target_for(guest_ea ea) const {
    const EmitEhTarget* entry = find_eh_target(ea);
    return entry == nullptr ? EhTarget::None : entry->target;
}

const EmitEhTarget* Lowerer::eh_target_for_site(std::size_t index) const {
    if (index >= insns_.size()) return nullptr;
    if (states_[index].structural) return nullptr;
    const DecodedInsn& insn = insns_[index];
    if ((insn.op != Op::Call && insn.op != Op::Jmp) ||
        insn.branch != BranchKind::Direct || !insn.branch_target) {
        return nullptr;
    }
    const guest_ea target = *insn.branch_target;
    if (target == kAllocaProbe16Ea) return nullptr;
    return find_eh_target(target);
}

void Lowerer::emit_eh_unimplemented(std::string& code, guest_ea target_ea,
                                    std::string_view name) const {
    code += kIndent + "rt::seh_unimplemented(" + detail::format_ea_upper(target_ea) + ", " +
            cpp_string_literal(comment_safe(
                name.empty() ? std::string("?") : std::string(name))) +
            ");\n";
    emit_return_value(code, true);
}

void Lowerer::record_eh_forbidden(std::size_t site_index,
                                  const EmitEhTarget& target,
                                  std::string_view form) {
    const DecodedInsn& insn = insns_[site_index];
    result_.fatal_errors.push_back(
        "eh_forbidden_reached source=" + detail::format_ea_upper(in_.entry_ea) +
        " site=" + detail::format_ea_upper(insn.ea) +
        " target=" + detail::format_ea_upper(target.ea) + " class=" +
        std::string(target.eh_class) + " form=" + std::string(form) +
        " forbidden EH target (not_generated)");
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
