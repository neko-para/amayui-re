#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

MemPlan Lowerer::plan_memory(const DecodedInsn& insn, const Operand& operand,
                             bool is_lea) const {
    MemPlan plan;
    if (operand.kind != OperandKind::Mem) {
        plan.ok = false;
        plan.reason = Reason::FormUnsupported;
        plan.detail = "not a memory operand";
        return plan;
    }
    const MemOperand& mem = operand.mem;
    const auto fail = [&](Reason reason, const std::string& detail) {
        plan.ok = false;
        plan.reason = reason;
        plan.detail = detail;
        return plan;
    };
    if (insn.seg_override != SegOverride::None &&
        !is_fsgs_segment(insn.seg_override)) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    const bool insn_fsgs = is_fsgs_segment(insn.seg_override);
    const bool mem_fsgs = is_fsgs_segment(mem.segment);
    if (insn_fsgs && mem_fsgs && insn.seg_override != mem.segment) {
        return fail(Reason::SegmentOverride, "conflicting segment override");
    }
    if (mem.address_width_bits != 32) {
        return fail(Reason::FormUnsupported, "address width");
    }
    if (!is_lea) {
        if (operand.width_bits != 8 && operand.width_bits != 16 &&
            operand.width_bits != 32 && operand.width_bits != 64) {
            return fail(Reason::FormUnsupported, "memory width");
        }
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

    if (is_lea) {
        // Indexed LEA computes a pointer only (width_bytes == 0) and reuses
        // the checked indexed frame offset.  Fail-closed for every form that
        // is not a clean negative-displacement GPR32 EBP index.
        // The check pass runs before the pending flow (pending_ is empty), so
        // it is optimistic about relation-known ESP operands; emission
        // re-checks pending_ and rejects the instruction (EspRelative/
        // ArgAddressTaken) instead of aliasing an un-materialized pending
        // slot. The final output therefore never silently lowers such a case.
        if (base_esp && std_stack_anchors_active() && !index_esp &&
            !index_ebp && !is_fsgs_segment(insn.seg_override) &&
            !is_fsgs_segment(mem.segment) &&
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
                return plan_memory(insn, nop, is_lea);
            }
        }
        if (frame_buffer_mode_ && base_ebp && mem.has_index) {
            const u8 width_bits =
                operand.width_bits == 0 ? 32u : operand.width_bits;
            if (is_indexed_frame_form(insn, mem, width_bits,
                                      /*width64_allowed=*/false)) {
                plan.kind = MemPlan::Kind::FrameIndexed;
                plan.index_reg = mem.index.index;
                plan.index_disp = static_cast<std::int32_t>(mem.disp);
                plan.index_scale = mem.scale == 0 ? 1u : mem.scale;
                plan.is_lea = true;
                return plan;
            }
        }
        // LEA ignores the segment prefix: it computes the offset only.
        if (base_esp || index_esp || index_ebp ||
            (base_ebp && mem.has_index) || index_ebx ||
            (base_ebx && mem.has_index)) {
            return fail(Reason::ArgAddressTaken,
                        "stack-relative address materialized");
        }
        if (base_ebx) {
            if (!frame_recognized() || mem.disp < 8) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (!classify_stack_arg_lea(mem, &stack_off, &byte_offset)) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            plan.kind = MemPlan::Kind::StackParam;
            plan.stack_off = stack_off;
            plan.byte_offset = byte_offset;
            plan.is_lea = true;
            return plan;
        }
        if (base_ebp) {
            if (!frame_recognized()) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            if (mem.disp < 0) {
                if (mem.disp <
                    std::numeric_limits<std::int32_t>::min()) {
                    return fail(Reason::FormUnsupported,
                                "stack displacement out of range");
                }
                plan.kind = MemPlan::Kind::FrameLocal;
                plan.frame_offset =
                    static_cast<u32>(static_cast<std::int32_t>(mem.disp));
                plan.is_lea = true;
                if (frame_buffer_mode_ &&
                    !frame_buffer_offset(
                        static_cast<std::int32_t>(mem.disp), 0).has_value()) {
                    return fail(Reason::FrameSlotUnknown,
                                "frame buffer address out of range");
                }
                return plan;
            }
            if (mem.disp < 8) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (!classify_stack_arg_lea(mem, &stack_off, &byte_offset)) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            plan.kind = MemPlan::Kind::StackParam;
            plan.stack_off = stack_off;
            plan.byte_offset = byte_offset;
            plan.is_lea = true;
            return plan;
        }
        plan.kind = MemPlan::Kind::General;
        return plan;
    }
    if (insn_fsgs || mem_fsgs) {
        // FS/GS segment memory: offset = base + index*scale + disp using the
        // current register values. Stack-base segment memory stays manual; no
        // new ESP/EBP tracking is introduced.
        if (base_esp || index_esp) {
            return fail(Reason::EspRelative,
                        "stack-pointer-relative segment memory");
        }
        if (index_ebp || (base_ebp && mem.has_index)) {
            return fail(Reason::FrameIndexed,
                        "indexed stack-base segment memory");
        }
        if (base_ebp) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base segment memory without frame mapping");
        }
        plan.kind = MemPlan::Kind::Segment;
        plan.segment = mem_fsgs ? mem.segment : insn.seg_override;
        return plan;
    }
    if (base_esp && !mem.has_index) {
        u32 stack_off = 0;
        u8 byte_offset = 0;
        if (classify_esp_stack_arg(insn, mem, operand.width_bits,
                                   &stack_off, &byte_offset)) {
            plan.kind = MemPlan::Kind::StackParam;
            plan.stack_off = stack_off;
            plan.byte_offset = byte_offset;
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
            reserve_width == 32 && reserve_lanes == 1) {
            if (!emit_active_) {
                plan.kind = MemPlan::Kind::PendingSlot;
                return plan;
            }
            const std::size_t after =
                static_cast<std::size_t>(push_bytes / 4);
            if (pending_.size() >= after + low_slot + 1) {
                const std::size_t low_index =
                    pending_.size() - 1 - after - low_slot;
                const PendingEntry& entry = pending_[low_index];
                if (entry.width_bits == 32 && !entry.value.empty() &&
                    entry.mnemonic == "reserve" &&
                    !entry.origins.empty() &&
                    entry.origins.front() == owner) {
                    plan.kind = MemPlan::Kind::PendingSlot;
                    plan.pending_slot_index = low_index;
                    return plan;
                }
            }
            return fail(Reason::EspRelative,
                        "pending reserve slot mismatch");
        }
    }
    if (base_esp || index_esp) {
        if (base_esp && !mem.has_index) {
            std::int64_t low_depth = 0;
            u8 lanes = 0;
            u8 alias_width = 0;
            if (operand.width_bits == 32 &&
                esp_pending_alias_info(insn, operand, &low_depth, &lanes,
                                       &alias_width) &&
                lanes == 1) {
                for (std::size_t j = 0; j < pending_.size(); ++j) {
                    const PendingEntry& entry = pending_[j];
                    if (!entry.depth_known || entry.depth != low_depth ||
                        entry.width_bits != 32 || entry.value.empty()) {
                        continue;
                    }
                    plan.kind = MemPlan::Kind::PendingSlot;
                    plan.pending_slot_index = j;
                    return plan;
                }
                if (!emit_active_) {
                    plan.kind = MemPlan::Kind::PendingSlot;
                    return plan;
                }
            }
            if (operand.width_bits == 32) {
                u8 relative_width = 0;
                if (esp_relative_pending_write_shape(insn, operand,
                                                     &relative_width) &&
                    relative_width == 32) {
                    std::size_t low_index = kNpos;
                    u8 relative_lanes = 0;
                    u8 slot_width = 0;
                    if (esp_pending_relative_slot(operand, &low_index,
                                                  &relative_lanes,
                                                  &slot_width) &&
                        relative_lanes == 1) {
                        plan.kind = MemPlan::Kind::PendingSlot;
                        plan.pending_slot_index = low_index;
                        return plan;
                    }
                    if (!emit_active_) {
                        plan.kind = MemPlan::Kind::PendingSlot;
                        return plan;
                    }
                }
            }
        }
        if (base_esp && std_stack_anchors_active() && !index_esp &&
            !index_ebp && !is_fsgs_segment(insn.seg_override) &&
            !is_fsgs_segment(mem.segment) &&
            (!emit_active_ || pending_.empty())) {
            const auto idx_it = index_by_ea_.find(insn.ea);
            std::int32_t ndisp = 0;
            if (idx_it != index_by_ea_.end() &&
                std_esp_mem_to_ebp(idx_it->second, mem, &ndisp)) {
                MemOperand nm = mem;
                nm.base = Reg{RegClass::Gpr32, 5};
                nm.disp = ndisp;
                Operand nop = operand;
                nop.mem = nm;
                return plan_memory(insn, nop, is_lea);
            }
        }
        return fail(Reason::EspRelative, "stack-pointer-relative memory");
    }
    if (base_ebp && mem.has_index) {
        const u8 width_bits =
            operand.width_bits == 0 ? 32u : operand.width_bits;
        const bool width64_allowed =
            find_x87_desc(insn.mnemonic) != nullptr ||
            is_mmx_instruction(insn);
        if (frame_buffer_mode_ && !index_ebp &&
            is_indexed_frame_form(insn, mem, width_bits,
                                  width64_allowed)) {
            plan.kind = MemPlan::Kind::FrameIndexed;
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
        const u64 relative = static_cast<u64>(mem.disp - 8);
        if (relative > 0x7fffffffull) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        u32 arg_off = 0;
        u32 declared_width = 32;
        bool width_unconfirmed = false;
        u8 byte_offset = 0;
        if (!find_declared_stack_param_covering(static_cast<u32>(relative),
                                                &arg_off, &declared_width,
                                                &width_unconfirmed,
                                                &byte_offset)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        if (declared_width > 32 &&
            (declared_width != 64 || width_unconfirmed)) {
            return fail(Reason::FormUnsupported, "stack_arg_width_gt32");
        }
        const u8 effective_arg_width = declared_width == 64 ? 64u : 32u;
        const u8 access_width =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (static_cast<u32>(byte_offset) * 8u + access_width >
            effective_arg_width) {
            return fail(Reason::FormUnsupported, "stack_arg_cross_slot");
        }
        plan.kind = MemPlan::Kind::StackParam;
        plan.stack_off = arg_off;
        plan.arg_width = effective_arg_width;
        plan.byte_offset = byte_offset;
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
            plan.kind = MemPlan::Kind::FrameLocal;
            plan.frame_offset =
                static_cast<u32>(static_cast<std::int32_t>(mem.disp));
            const u8 width_bits =
                operand.width_bits == 0 ? 32u : operand.width_bits;
            const std::uint64_t d =
                static_cast<std::uint64_t>(-mem.disp);
            if (width_bits == 0 || (width_bits % 8u) != 0 ||
                static_cast<std::uint64_t>(width_bits / 8u) > d) {
                return fail(Reason::FrameSlotUnknown,
                            "stack slot crosses EBP");
            }
            if (frame_buffer_mode_ &&
                !frame_buffer_offset(
                    static_cast<std::int32_t>(mem.disp), width_bits)
                     .has_value()) {
                return fail(Reason::FrameSlotUnknown,
                            "frame buffer slot out of range");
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
        const u64 relative = static_cast<u64>(mem.disp - 8);
        if (relative > 0x7fffffffull) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        u32 arg_off = 0;
        u32 declared_width = 32;
        bool width_unconfirmed = false;
        u8 byte_offset = 0;
        if (!find_stack_param_covering(static_cast<u32>(relative), &arg_off,
                                       &declared_width, &width_unconfirmed,
                                       &byte_offset)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        if (declared_width > 32 &&
            (declared_width != 64 || width_unconfirmed)) {
            return fail(Reason::FormUnsupported, "stack_arg_width_gt32");
        }
        const u8 effective_arg_width = declared_width == 64 ? 64u : 32u;
        const u8 access_width =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (static_cast<u32>(byte_offset) * 8u + access_width >
            effective_arg_width) {
            return fail(Reason::FormUnsupported, "stack_arg_cross_slot");
        }
        plan.kind = MemPlan::Kind::StackParam;
        plan.stack_off = arg_off;
        plan.arg_width = effective_arg_width;
        plan.byte_offset = byte_offset;
        return plan;
    }
    plan.kind = MemPlan::Kind::General;
    return plan;
}

std::string Lowerer::new_temp() {
    return "t" + std::to_string(temp_counter_++);
}

std::string Lowerer::read_address(const MemOperand& mem) const {
    std::string text;
    const auto append = [&](const std::string& part) {
        if (!text.empty()) text += " + ";
        text += part;
    };
    if (mem.has_base) {
        const char* name = detail::value_gpr32_name(mem.base.index);
        append(name);
    }
    if (mem.has_index) {
        const u8 scale = mem.scale == 0 ? 1 : mem.scale;
        append("(" + std::string(detail::value_gpr32_name(mem.index.index)) + " * " +
               detail::format_u32_literal(scale) + ")");
    }
    if (mem.has_disp && mem.disp != 0) {
        append(detail::format_u32_literal(static_cast<u32>(mem.disp)));
    }
    if (text.empty()) text = detail::format_u32_literal(0);
    return text;
}

ReadResult Lowerer::read_reg(const Reg& reg) const {
    ReadResult result;
    u8 parent = 0;
    u8 width = 0;
    u8 shift = 0;
    if (!gpr_parent(reg, &parent, &width, &shift)) {
        result.ok = false;
        result.reason = Reason::FormUnsupported;
        result.detail = "unsupported register read";
        return result;
    }
    if (parent == 5 && frame_recognized()) {
        if (width == 32) {
            result.expr = "rt::frame_base()";
            return result;
        }
        if (width == 16) {
            result.expr = "(rt::frame_base() & 0x0000ffffu)";
            return result;
        }
    }
    if (!is_value_gpr_index(parent)) {
        result.ok = false;
        result.reason = Reason::FrameRegisterRead;
        result.detail = "stack-base register read";
        return result;
    }
    const std::string name = detail::value_gpr32_name(parent);
    if (width == 32) {
        result.expr = name;
    } else if (width == 16) {
        result.expr = "(" + name + " & 0x0000ffffu)";
    } else if (shift == 0) {
        result.expr = "(" + name + " & 0x000000ffu)";
    } else {
        result.expr = "((" + name + " >> 0x00000008u) & 0x000000ffu)";
    }
    return result;
}

ReadResult Lowerer::read_operand(const Operand& operand,
                                 const DecodedInsn& insn,
                                 bool is_lea) const {
    ReadResult result;
    if (operand.kind == OperandKind::Reg) {
        u8 parent = 0;
        u8 rwidth = 0;
        u8 shift = 0;
        if (gpr_parent(operand.reg, &parent, &rwidth, &shift) &&
            parent == 4 && (rwidth == 32 || rwidth == 16) &&
            std_stack_anchors_active()) {
            const auto idx_it = index_by_ea_.find(insn.ea);
            std::int64_t esp_delta = 0;
            // Any live pending slot keeps the ESP value on the legacy
            // EspSlot/dyn bridge (whose coordinates are Stage3 work): mixing
            // the relation value with an EspSlot value in the same function
            // would give two different ESP values. Only a completely empty
            // pending stack may use the relation anchor value.
            const bool pending_blocks = !pending_.empty();
            if (!pending_blocks && idx_it != index_by_ea_.end() &&
                std_esp_relation_known(idx_it->second, &esp_delta)) {
                std::string base = "rt::frame_base()";
                if (esp_delta != 0) {
                    base = "(rt::frame_base() + " +
                           detail::format_u32_literal(static_cast<u32>(esp_delta)) + ")";
                }
                if (rwidth == 16) {
                    base = "(" + base + " & 0x0000ffffu)";
                }
                result.expr = base;
                return result;
            }
        }
        return read_reg(operand.reg);
    }
    if (operand.kind == OperandKind::Imm) {
        result.expr = detail::format_u32_literal(static_cast<u32>(operand.imm));
        return result;
    }
    if (operand.kind != OperandKind::Mem) {
        result.ok = false;
        result.reason = Reason::FormUnsupported;
        result.detail = "unsupported source operand";
        return result;
    }
    const MemPlan plan = plan_memory(insn, operand, is_lea);
    if (!plan.ok) {
        result.ok = false;
        result.reason = plan.reason;
        result.detail = plan.detail;
        return result;
    }
    const u8 width = operand.width_bits == 0 ? 32 : operand.width_bits;
    if (plan.kind == MemPlan::Kind::PendingSlot) {
        if (width != 32 || plan.pending_slot_index >= pending_.size() ||
            pending_[plan.pending_slot_index].width_bits != 32 ||
            pending_[plan.pending_slot_index].value.empty()) {
            result.ok = false;
            result.reason = Reason::EspRelative;
            result.detail = "pending stack slot is not writable";
            return result;
        }
        result.expr = pending_[plan.pending_slot_index].value;
        return result;
    }
    if (plan.kind == MemPlan::Kind::General) {
        result.expr = "rt::rd" + std::to_string(width) + "(" +
                      read_address(operand.mem) + ")";
        return result;
    }
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) {
            result.ok = false;
            result.reason = Reason::SegmentOverride;
            result.detail = "segment helper unavailable";
            return result;
        }
        result.expr = "rt::" + std::string(seg) + "_read" +
                      std::to_string(width) + "(" + read_address(operand.mem) +
                      ")";
        return result;
    }
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) {
            result.ok = false;
            result.reason = Reason::FrameSlotUnknown;
            result.detail = "frame indexed access without frame buffer";
            return result;
        }
        result.expr =
            "rt::frame_rd" + std::to_string(width) + "(frame_buf, " +
            frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                      plan.index_scale, width) +
            ")";
        return result;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        if (frame_buffer_mode_) {
            const auto off = frame_buffer_offset(
                static_cast<std::int32_t>(plan.frame_offset), width);
            if (!off.has_value()) {
                result.ok = false;
                result.reason = Reason::FrameSlotUnknown;
                result.detail = "frame buffer slot out of range";
                return result;
            }
            result.expr = "rt::frame_rd" + std::to_string(width) +
                          "(frame_buf, " + hex_compact(*off) + ")";
            return result;
        }
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), width, &shift_bits);
        if (slot != nullptr) {
            result.expr = promoted_local_read(*slot, shift_bits, width);
            return result;
        }
        result.expr = "rt::rd" + std::to_string(width) +
                      "(rt::frame_base() + " + detail::format_u32_literal(plan.frame_offset) + ")";
        return result;
    }
    if (packed_args_active_) {
        const auto it = packed_args_slots_.find(plan.stack_off);
        if (it != packed_args_slots_.end()) {
            const u32 byte_off = it->second.offset + plan.byte_offset;
            result.expr = "rt::frame_rd" + std::to_string(width) +
                          "(packed_args, " + hex_compact(byte_off) + ")";
            return result;
        }
    }
    if (frame_buffer_mode_) {
        const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_off);
        if (it != fuzzy_sp_arg_buf_off_.end()) {
            const u32 byte_off = it->second.offset + plan.byte_offset;
            result.expr = "rt::frame_rd" + std::to_string(width) +
                          "(frame_buf, " + hex_compact(byte_off) + ")";
            return result;
        }
    }
    const std::string name = "arg" + std::to_string(plan.stack_off / 4u);
    if (plan.arg_width == 64) {
        const u32 shift = static_cast<u32>(plan.byte_offset) * 8u;
        if (shift == 0 && width == 32) {
            result.expr = "static_cast<std::uint32_t>(" + name + ")";
        } else if (shift == 0) {
            result.expr = "static_cast<std::uint32_t>(" + name + " & " +
                          detail::format_u32_literal(width_mask(width)) + ")";
        } else if (width == 32 && shift == 32) {
            result.expr = "static_cast<std::uint32_t>(" + name + " >> " +
                          detail::format_u32_literal(shift) + ")";
        } else {
            result.expr = "static_cast<std::uint32_t>((" + name + " >> " +
                          detail::format_u32_literal(shift) + ") & " +
                          detail::format_u32_literal(width_mask(width)) + ")";
        }
        return result;
    }
    if (plan.byte_offset == 0 && width == 32) {
        result.expr = name;
    } else {
        result.expr = "((" + name + " >> " +
                      detail::format_u32_literal(static_cast<u32>(plan.byte_offset) * 8u) + ") & " +
                      detail::format_u32_literal(width_mask(width)) + ")";
    }
    return result;
}

bool Lowerer::assign_gpr(const Reg& reg, const std::string& value_expr,
                         std::string& code, Reason* fail_reason,
                         std::string* fail_detail) {
    u8 parent = 0;
    u8 width = 0;
    u8 shift = 0;
    if (!gpr_parent(reg, &parent, &width, &shift)) {
        *fail_reason = Reason::FormUnsupported;
        *fail_detail = "unsupported register write";
        return false;
    }
    if (!is_value_gpr_index(parent)) {
        *fail_reason = Reason::FrameModified;
        *fail_detail = "stack-base register write";
        return false;
    }
    const std::string name = detail::value_gpr32_name(parent);
    code += kIndent;
    if (width == 32) {
        code += name + " = " + value_expr + ";\n";
        return true;
    }
    if (width == 16) {
        code += name + " = (" + name + " & 0xffff0000u) | (" + value_expr +
                " & 0x0000ffffu);\n";
    } else if (shift == 0) {
        code += name + " = (" + name + " & 0xffffff00u) | (" + value_expr +
                " & 0x000000ffu);\n";
    } else {
        code += name + " = (" + name + " & 0xffff00ffu) | ((" + value_expr +
                " & 0x000000ffu) << 0x00000008u);\n";
    }
    return true;
}

bool Lowerer::write_memory(const Operand& dst, const std::string& value_expr,
                           const DecodedInsn& insn, std::string& code,
                           Reason* fail_reason, std::string* fail_detail) {
    const MemPlan plan = plan_memory(insn, dst, false);
    if (!plan.ok) {
        *fail_reason = plan.reason;
        *fail_detail = plan.detail;
        return false;
    }
    const u8 width = dst.width_bits;
    if (width != 8 && width != 16 && width != 32) {
        *fail_reason = Reason::FormUnsupported;
        *fail_detail = "memory width";
        return false;
    }
    const u32 mask = width_mask(width);
    const auto masked = [&](const std::string& expr) {
        return width == 32 ? expr : "(" + expr + " & " + detail::format_u32_literal(mask) + ")";
    };
    if (plan.kind == MemPlan::Kind::PendingSlot) {
        if (width != 32 || plan.pending_slot_index >= pending_.size()) {
            *fail_reason = Reason::EspRelative;
            *fail_detail = "pending stack slot width";
            return false;
        }
        const PendingEntry& entry = pending_[plan.pending_slot_index];
        if (entry.width_bits != 32 || entry.value.empty()) {
            *fail_reason = Reason::EspRelative;
            *fail_detail = "pending stack slot is not writable";
            return false;
        }
        if (entry.is_addr_slot) {
            code += kIndent + "rt::wr32(" + entry.value + ", " + value_expr +
                    ");\n";
        } else {
            code += kIndent + entry.value + " = " + value_expr + ";\n";
        }
        return true;
    }
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) {
            *fail_reason = Reason::SegmentOverride;
            *fail_detail = "segment helper unavailable";
            return false;
        }
        code += kIndent + "rt::" + std::string(seg) + "_write" +
                std::to_string(width) + "(" + read_address(dst.mem) + ", " +
                masked(value_expr) + ");\n";
        return true;
    }
    code += kIndent;
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) {
            *fail_reason = Reason::FrameSlotUnknown;
            *fail_detail = "frame indexed access without frame buffer";
            return false;
        }
        code += "rt::frame_wr" + std::to_string(width) +
                "(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, width) +
                ", " + masked(value_expr) + ");\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal && frame_buffer_mode_) {
        const auto off = frame_buffer_offset(
            static_cast<std::int32_t>(plan.frame_offset), width);
        if (!off.has_value()) {
            *fail_reason = Reason::FrameSlotUnknown;
            *fail_detail = "frame buffer slot out of range";
            return false;
        }
        code += "rt::frame_wr" + std::to_string(width) +
                "(frame_buf, " + hex_compact(*off) + ", " +
                masked(value_expr) + ");\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), width,
            &shift_bits);
        if (slot != nullptr) {
            code += promoted_local_write(*slot, shift_bits, width,
                                         value_expr) +
                    ";\n";
            return true;
        }
    }
    if (plan.kind == MemPlan::Kind::StackParam) {
        if (packed_args_active_) {
            const auto it = packed_args_slots_.find(plan.stack_off);
            if (it != packed_args_slots_.end()) {
                const u32 byte_off = it->second.offset + plan.byte_offset;
                code += "rt::frame_wr" + std::to_string(width) +
                        "(packed_args, " + hex_compact(byte_off) + ", " +
                        masked(value_expr) + ");\n";
                return true;
            }
        }
        if (frame_buffer_mode_) {
            const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_off);
            if (it != fuzzy_sp_arg_buf_off_.end()) {
                const u32 byte_off = it->second.offset + plan.byte_offset;
                code += "rt::frame_wr" + std::to_string(width) +
                        "(frame_buf, " + hex_compact(byte_off) + ", " +
                        masked(value_expr) + ");\n";
                return true;
            }
        }
        const std::string name = "arg" + std::to_string(plan.stack_off / 4u);
        if (plan.arg_width == 64) {
            const u32 shift = static_cast<u32>(plan.byte_offset) * 8u;
            const u64 mask64 = width == 32 ? 0xFFFFFFFFull
                                           : ((u64{1} << width) - u64{1});
            const u64 keep64 = ~(mask64 << shift);
            code += name + " = (" + name + " & " + hex_u64(keep64) + ") | ";
            if (shift == 0) {
                code += "static_cast<std::uint64_t>(" + masked(value_expr) +
                        ")";
            } else {
                code += "(static_cast<std::uint64_t>(" + masked(value_expr) +
                        ") << " + detail::format_u32_literal(shift) + ")";
            }
            code += ";\n";
            return true;
        }
        if (width == 32 && plan.byte_offset == 0) {
            code += name + " = " + value_expr + ";\n";
            return true;
        }
        const u32 shift = static_cast<u32>(plan.byte_offset) * 8u;
        const u32 keep = ~(mask << shift);
        code += name + " = (" + name + " & " + detail::format_u32_literal(keep) + ") | ";
        if (shift == 0) {
            code += "(" + value_expr + " & " + detail::format_u32_literal(mask) + ")";
        } else {
            code += "((" + value_expr + " & " + detail::format_u32_literal(mask) + ") << " +
                    detail::format_u32_literal(shift) + ")";
        }
        code += ";\n";
        return true;
    }
    std::string address;
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        address = "rt::frame_base() + " + detail::format_u32_literal(plan.frame_offset);
    } else {
        address = read_address(dst.mem);
    }
    code += "rt::wr" + std::to_string(width) + "(" + address + ", " +
            masked(value_expr) + ");\n";
    return true;
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
