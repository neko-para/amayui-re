// Module 03 M1a Action IR validation and names (design-03-m1a-action-ir §3.5).
#include "codegen/action_ir.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace age::engine::codegen::action {

const char* action_kind_name(ActionKind kind) noexcept {
    switch (kind) {
        case ActionKind::Assign: return "Assign";
        case ActionKind::Load: return "Load";
        case ActionKind::Store: return "Store";
        case ActionKind::IntOp: return "IntOp";
        case ActionKind::Compare: return "Compare";
        case ActionKind::AddressOf: return "AddressOf";
        case ActionKind::Branch: return "Branch";
        case ActionKind::Jump: return "Jump";
        case ActionKind::Return: return "Return";
        case ActionKind::CallSite: return "CallSite";
        case ActionKind::Opaque: return "Opaque";
        case ActionKind::FrameStructure: return "FrameStructure";
        case ActionKind::CalleeSavedSave: return "CalleeSavedSave";
        case ActionKind::CalleeSavedRestore: return "CalleeSavedRestore";
        case ActionKind::CallArgPush: return "CallArgPush";
        case ActionKind::CallCleanup: return "CallCleanup";
        case ActionKind::Nop: return "Nop";
        case ActionKind::AbiCall: return "AbiCall";
        case ActionKind::ZeroReg: return "ZeroReg";
    }
    return "Unknown";
}

bool is_zeroing_intop_payload(const IntOpPayload& payload) noexcept {
    return (payload.op == IntOpKind::Xor || payload.op == IntOpKind::Sub) &&
           payload.has_source &&
           payload.width_bits == 32 && payload.dst != Gpr32::Esp &&
           payload.dst != Gpr32::Ebp &&
           payload.source.kind == ValueKind::GuestGpr &&
           payload.source.width_bits == 32 &&
           payload.source.byte_offset == 0 &&
           payload.source.gpr == payload.dst &&
           payload.source.gpr != Gpr32::Esp &&
           payload.source.gpr != Gpr32::Ebp;
}

bool is_zeroing_intop(const ActionNode& node) noexcept {
    if (node.kind != ActionKind::IntOp) {
        return false;
    }
    const auto* payload = std::get_if<IntOpPayload>(&node.payload);
    return payload != nullptr && is_zeroing_intop_payload(*payload);
}

const char* opaque_reason_name(OpaqueReason reason) noexcept {
    switch (reason) {
        case OpaqueReason::None: return "None";
        case OpaqueReason::NoExtractionRule: return "NoExtractionRule";
        case OpaqueReason::MemoryReadModifyWrite: return "MemoryReadModifyWrite";
        case OpaqueReason::UnsupportedMemoryAddressForm:
            return "UnsupportedMemoryAddressForm";
        case OpaqueReason::UnsupportedWidth: return "UnsupportedWidth";
        case OpaqueReason::FrameRegisterValue: return "FrameRegisterValue";
        case OpaqueReason::EhStructuralForm: return "EhStructuralForm";
        case OpaqueReason::SegmentAccessForm: return "SegmentAccessForm";
        case OpaqueReason::StackPopToValue: return "StackPopToValue";
        case OpaqueReason::UnsupportedStructuralForm:
            return "UnsupportedStructuralForm";
        case OpaqueReason::Other: return "Other";
    }
    return "Unknown";
}

namespace {

bool fail(ActionProgramValidation* error, const char* code, std::string reason,
          std::optional<NodeId> node = std::nullopt,
          std::optional<BlockId> block = std::nullopt) {
    if (error != nullptr) {
        error->code = code;
        error->reason = std::move(reason);
        error->node = node;
        error->block = block;
    }
    return false;
}

bool is_callee_saved(Gpr32 reg) {
    return reg == Gpr32::Ebx || reg == Gpr32::Esi || reg == Gpr32::Edi;
}

bool valid_width_offset(u8 width_bits, u8 byte_offset) {
    if (width_bits == 32) {
        return byte_offset == 0;
    }
    if (width_bits == 8) {
        return byte_offset == 0 || byte_offset == 1;
    }
    return false;
}

bool valid_value_ref(const ValueRef& value) {
    switch (value.kind) {
        case ValueKind::GuestGpr:
        case ValueKind::Immediate:
        case ValueKind::Flags:
        case ValueKind::Memory:
            return true;
        case ValueKind::DataRef:
        case ValueKind::ImportDecisionRef:
            // M1a has no ModuleData/ImportDecision producer; a reference here
            // is an unimplemented-slice error, not a value to guess.
            return false;
    }
    return false;
}

bool payload_matches_kind(ActionKind kind, const ActionNode& node) {
    switch (kind) {
        case ActionKind::Assign:
            return std::holds_alternative<AssignPayload>(node.payload);
        case ActionKind::Load:
            return std::holds_alternative<LoadPayload>(node.payload);
        case ActionKind::Store:
            return std::holds_alternative<StorePayload>(node.payload);
        case ActionKind::IntOp:
            return std::holds_alternative<IntOpPayload>(node.payload);
        case ActionKind::Compare:
            return std::holds_alternative<ComparePayload>(node.payload);
        case ActionKind::AddressOf:
            return std::holds_alternative<AddressOfPayload>(node.payload);
        case ActionKind::Branch:
            return std::holds_alternative<BranchPayload>(node.payload);
        case ActionKind::Jump:
            return std::holds_alternative<JumpPayload>(node.payload);
        case ActionKind::Return:
            return std::holds_alternative<ReturnPayload>(node.payload);
        case ActionKind::CallSite:
            return std::holds_alternative<CallSitePayload>(node.payload);
        case ActionKind::Opaque:
            return std::holds_alternative<OpaquePayload>(node.payload);
        case ActionKind::FrameStructure:
            return std::holds_alternative<FrameStructurePayload>(node.payload);
        case ActionKind::CalleeSavedSave:
        case ActionKind::CalleeSavedRestore:
            return std::holds_alternative<CalleeSavedPayload>(node.payload);
        case ActionKind::CallArgPush:
            return std::holds_alternative<CallArgPushPayload>(node.payload);
        case ActionKind::CallCleanup:
            return std::holds_alternative<CallCleanupPayload>(node.payload);
        case ActionKind::Nop:
            return std::holds_alternative<NopPayload>(node.payload);
        case ActionKind::AbiCall:
            return std::holds_alternative<AbiCallPayload>(node.payload);
        case ActionKind::ZeroReg:
            return std::holds_alternative<ZeroRegPayload>(node.payload);
    }
    return false;
}

bool valid_abi_call_arg(const AbiCallArg& arg, std::size_t index,
                        bool* reg_seen) {
    if (arg.width_bits != 32) {
        return false;
    }
    switch (arg.kind) {
        case AbiCallArgKind::Gpr:
            return arg.gpr != Gpr32::Esp && arg.push_ea != 0;
        case AbiCallArgKind::Imm32:
            return arg.push_ea != 0;
        case AbiCallArgKind::Reg:
            if (arg.push_ea != 0 || index != 0 || *reg_seen ||
                arg.gpr != Gpr32::Ecx) {
                return false;
            }
            *reg_seen = true;
            return true;
    }
    return false;
}

bool is_successor(const ActionBlock& block, BlockId target) {
    for (const BlockId successor : block.successors) {
        if (successor == target) {
            return true;
        }
    }
    return false;
}

}  // namespace

const ActionNode* action_node_by_id(const ActionProgram& program, NodeId id) {
    const auto it = std::lower_bound(
        program.nodes.begin(), program.nodes.end(), id,
        [](const ActionNode& node, NodeId key) { return node.id < key; });
    if (it == program.nodes.end() || !(it->id == id)) {
        return nullptr;
    }
    return &*it;
}

bool action_sources_unique(const ActionProgram& program, guest_ea* duplicate_ea,
                           NodeId* first_node, NodeId* second_node) {
    std::map<guest_ea, NodeId> first_by_ea;
    for (const ActionNode& node : program.nodes) {
        for (const SourceRef& source : node.sources) {
            const auto inserted = first_by_ea.emplace(source.ea, node.id);
            if (!inserted.second) {
                if (duplicate_ea != nullptr) {
                    *duplicate_ea = source.ea;
                }
                if (first_node != nullptr) {
                    *first_node = inserted.first->second;
                }
                if (second_node != nullptr) {
                    *second_node = node.id;
                }
                return false;
            }
        }
    }
    return true;
}

bool validate_action_program(const ActionProgram& program,
                             ActionProgramValidation* error) {
    if (program.version != ActionIrVersion::M1a &&
        program.version != ActionIrVersion::M1b) {
        return fail(error, "action.version",
                    "ActionProgram version is not M1a or M1b");
    }
    if (program.function_ea == 0) {
        return fail(error, "action.function_ea", "function_ea must be non-zero");
    }
    if (program.blocks.empty()) {
        return fail(error, "action.empty_blocks", "blocks must not be empty");
    }
    if (program.nodes.empty()) {
        return fail(error, "action.empty_nodes", "nodes must not be empty");
    }
    if (program.entry.value >= program.blocks.size()) {
        return fail(error, "action.entry", "entry block index is out of range",
                    std::nullopt, program.entry);
    }

    // Block skeleton: label presence and successor indices.
    for (std::size_t b = 0; b < program.blocks.size(); ++b) {
        const ActionBlock& block = program.blocks[b];
        const BlockId block_id{static_cast<u32>(b)};
        if (!block.label_ea.has_value()) {
            return fail(error, "action.block_label",
                        "block label_ea must be present", std::nullopt, block_id);
        }
        for (const BlockId successor : block.successors) {
            if (successor.value >= program.blocks.size()) {
                return fail(error, "action.block_successor",
                            "successor index is out of range", std::nullopt,
                            block_id);
            }
        }
    }

    // NodeId ordering/identity.
    std::map<u32, std::size_t> node_index;
    for (std::size_t i = 0; i < program.nodes.size(); ++i) {
        const ActionNode& node = program.nodes[i];
        if (node.id.value == 0) {
            return fail(error, "action.node_id_zero", "NodeId 0 is invalid",
                        node.id);
        }
        if (i > 0 && !(program.nodes[i - 1].id < node.id)) {
            return fail(error, "action.node_order",
                        "nodes must be strictly ordered by ascending NodeId",
                        node.id);
        }
        if (!node_index.emplace(node.id.value, i).second) {
            return fail(error, "action.node_duplicate",
                        "duplicate NodeId", node.id);
        }
    }

    // Node fields: payload/kind, sources, value refs, requirements, basic
    // per-kind self-consistency.
    for (const ActionNode& node : program.nodes) {
        if (node.kind == ActionKind::AbiCall &&
            program.version == ActionIrVersion::M1a) {
            return fail(error, "action.abicall_unimplemented",
                        "AbiCall is a reserved M1b slot and is not implemented "
                        "in M1a",
                        node.id);
        }
        if (node.kind == ActionKind::ZeroReg &&
            program.version == ActionIrVersion::M1a) {
            return fail(error, "action.zeroreg_unimplemented",
                        "ZeroReg is an M1b/v2 Composite and is not valid in "
                        "M1a",
                        node.id);
        }
        if (!payload_matches_kind(node.kind, node)) {
            return fail(error, "action.payload_mismatch",
                        "node kind and payload variant do not match", node.id);
        }
        if (node.sources.empty()) {
            return fail(error, "action.sources_empty",
                        "every node must have at least one source", node.id);
        }
        for (std::size_t s = 1; s < node.sources.size(); ++s) {
            const SourceRef& prev = node.sources[s - 1];
            const SourceRef& cur = node.sources[s];
            if (prev.ea > cur.ea || (prev.ea == cur.ea && prev.length > cur.length)) {
                return fail(error, "action.sources_order",
                            "sources must be sorted by (ea, length)", node.id);
            }
        }
        for (const ValueRef& input : node.inputs) {
            if (!valid_value_ref(input)) {
                return fail(error, "action.unimplemented_value_ref",
                            "DataRef/ImportDecisionRef is not implemented in "
                            "M1a",
                            node.id);
            }
        }
        for (const ValueRef& output : node.outputs) {
            if (!valid_value_ref(output)) {
                return fail(error, "action.unimplemented_value_ref",
                            "DataRef/ImportDecisionRef is not implemented in "
                            "M1a",
                            node.id);
            }
        }
        if (!node.requirements.empty()) {
            return fail(error, "action.requirements_unimplemented",
                        "requirements are empty in M1a", node.id);
        }
        if (node.effects.unknown && node.kind != ActionKind::Opaque &&
            node.kind != ActionKind::CallSite &&
            node.kind != ActionKind::AbiCall) {
            return fail(error, "action.unknown_effect",
                        "only Opaque/CallSite/AbiCall carry unknown effects",
                        node.id);
        }

        switch (node.kind) {
            case ActionKind::Assign: {
                const auto& p = std::get<AssignPayload>(node.payload);
                if ((p.dst_width_bits != 32 && p.dst_width_bits != 8) ||
                    !valid_width_offset(p.dst_width_bits, p.dst_byte_offset) ||
                    p.dst == Gpr32::Esp || p.dst == Gpr32::Ebp) {
                    return fail(error, "action.assign_shape",
                                "Assign destination GPR/width is invalid",
                                node.id);
                }
                if ((p.src_width_bits != 32 && p.src_width_bits != 8) ||
                    !valid_width_offset(p.src_width_bits, p.src_byte_offset) ||
                    p.src_width_bits != p.dst_width_bits ||
                    (!p.source_is_imm &&
                     (p.src == Gpr32::Esp || p.src == Gpr32::Ebp))) {
                    return fail(error, "action.assign_shape",
                                "Assign source GPR/width is invalid", node.id);
                }
                break;
            }
            case ActionKind::Load: {
                const auto& p = std::get<LoadPayload>(node.payload);
                if ((p.dst_width_bits != 32 && p.dst_width_bits != 8) ||
                    !valid_width_offset(p.dst_width_bits, p.dst_byte_offset) ||
                    p.dst == Gpr32::Esp || p.dst == Gpr32::Ebp ||
                    p.mem.width_bits != p.dst_width_bits || !p.mem.read ||
                    p.mem.write) {
                    return fail(error, "action.load_shape",
                                "Load destination/width/memory shape is "
                                "invalid",
                                node.id);
                }
                break;
            }
            case ActionKind::Store: {
                const auto& p = std::get<StorePayload>(node.payload);
                if ((p.mem.width_bits != 32 && p.mem.width_bits != 8) ||
                    !p.mem.write || p.mem.read ||
                    p.src_width_bits != p.mem.width_bits ||
                    !valid_width_offset(p.src_width_bits, p.src_byte_offset) ||
                    (!p.source_is_imm &&
                     (p.src == Gpr32::Esp || p.src == Gpr32::Ebp))) {
                    return fail(error, "action.store_shape",
                                "Store memory/source shape is invalid", node.id);
                }
                break;
            }
            case ActionKind::IntOp: {
                const auto& p = std::get<IntOpPayload>(node.payload);
                if (p.width_bits != 32 || p.dst == Gpr32::Esp ||
                    p.dst == Gpr32::Ebp) {
                    return fail(error, "action.intop_shape",
                                "IntOp is 32-bit and targets a non-frame GPR",
                                node.id);
                }
                if ((p.op == IntOpKind::Inc) == p.has_source) {
                    return fail(error, "action.intop_shape",
                                "IntOp source presence does not match the op",
                                node.id);
                }
                if (p.has_source && !valid_value_ref(p.source)) {
                    return fail(error, "action.intop_shape",
                                "IntOp source value is not supported in M1a",
                                node.id);
                }
                break;
            }
            case ActionKind::Compare: {
                const auto& p = std::get<ComparePayload>(node.payload);
                if ((p.width_bits != 32 && p.width_bits != 8) ||
                    p.lhs.kind != ValueKind::GuestGpr ||
                    p.lhs.width_bits != p.width_bits ||
                    p.lhs.gpr == Gpr32::Esp || p.lhs.gpr == Gpr32::Ebp ||
                    !valid_value_ref(p.rhs)) {
                    return fail(error, "action.compare_shape",
                                "Compare width/lhs/rhs shape is invalid",
                                node.id);
                }
                break;
            }
            case ActionKind::AddressOf: {
                const auto& p = std::get<AddressOfPayload>(node.payload);
                if (p.width_bits != 32 || p.dst == Gpr32::Esp ||
                    p.dst == Gpr32::Ebp || !p.address.is_lea_address ||
                    p.address.width_bits != 32) {
                    return fail(error, "action.addressof_shape",
                                "AddressOf destination/address shape is invalid",
                                node.id);
                }
                break;
            }
            case ActionKind::Branch: {
                const auto& p = std::get<BranchPayload>(node.payload);
                if (p.cond == Cond::None || p.target.value >= program.blocks.size()) {
                    return fail(error, "action.branch_shape",
                                "Branch condition/target is invalid", node.id);
                }
                break;
            }
            case ActionKind::Jump: {
                const auto& p = std::get<JumpPayload>(node.payload);
                if (p.target.value >= program.blocks.size()) {
                    return fail(error, "action.jump_shape",
                                "Jump target is invalid", node.id);
                }
                break;
            }
            case ActionKind::Return:
                break;
            case ActionKind::CallSite: {
                const auto& p = std::get<CallSitePayload>(node.payload);
                if (p.fact.call_ea == 0 ||
                    p.fact.call_ea != node.sources.front().ea) {
                    return fail(error, "action.callsite_shape",
                                "CallSite fact reference does not name this "
                                "instruction",
                                node.id);
                }
                switch (p.target_form) {
                    case CallTargetForm::Direct:
                        break;
                    case CallTargetForm::Register:
                        break;
                    case CallTargetForm::Memory:
                        if (!p.target_mem.is_call_target ||
                            p.target_mem.width_bits != 32 ||
                            p.target_mem.read || p.target_mem.write) {
                            return fail(error, "action.callsite_shape",
                                        "memory CallSite target shape is "
                                        "invalid",
                                        node.id);
                        }
                        break;
                }
                std::set<u32> seen_args;
                for (const NodeId arg_id : p.arg_nodes) {
                    const auto it = node_index.find(arg_id.value);
                    if (it == node_index.end()) {
                        return fail(error, "action.callsite_arg_dangling",
                                    "CallSite arg node does not exist", node.id);
                    }
                    if (program.nodes[it->second].kind != ActionKind::CallArgPush) {
                        return fail(error, "action.callsite_arg_kind",
                                    "CallSite arg node is not CallArgPush",
                                    node.id);
                    }
                    if (!seen_args.insert(arg_id.value).second) {
                        return fail(error, "action.callsite_arg_duplicate",
                                    "CallSite arg node is duplicated", node.id);
                    }
                }
                if (p.has_cleanup) {
                    if (!p.cleanup_node.has_value()) {
                        return fail(error, "action.callsite_cleanup",
                                    "CallSite has_cleanup requires cleanup_node",
                                    node.id);
                    }
                    const auto it = node_index.find(p.cleanup_node->value);
                    if (it == node_index.end()) {
                        return fail(error, "action.callsite_cleanup_dangling",
                                    "CallSite cleanup node does not exist",
                                    node.id);
                    }
                    if (program.nodes[it->second].kind != ActionKind::CallCleanup) {
                        return fail(error, "action.callsite_cleanup_kind",
                                    "CallSite cleanup node is not CallCleanup",
                                    node.id);
                    }
                    const auto& cleanup = std::get<CallCleanupPayload>(
                        program.nodes[it->second].payload);
                    if (cleanup.imm_bytes != p.cleanup_bytes) {
                        return fail(error, "action.callsite_cleanup_bytes",
                                    "CallSite cleanup bytes disagree with the "
                                    "CallCleanup node",
                                    node.id);
                    }
                } else if (p.cleanup_node.has_value() || p.cleanup_bytes != 0) {
                    return fail(error, "action.callsite_cleanup",
                                "CallSite without cleanup must not carry a "
                                "cleanup node/bytes",
                                node.id);
                }
                break;
            }
            case ActionKind::Opaque: {
                const auto& p = std::get<OpaquePayload>(node.payload);
                if (p.reason == OpaqueReason::None ||
                    p.op == Op::Unclassified || !node.effects.unknown) {
                    return fail(error, "action.opaque_shape",
                                "Opaque requires a structured reason, a "
                                "classified op and unknown=true effects",
                                node.id);
                }
                break;
            }
            case ActionKind::FrameStructure: {
                const auto& p = std::get<FrameStructurePayload>(node.payload);
                if (!node.effects.stack.has_value()) {
                    return fail(error, "action.frame_shape",
                                "FrameStructure requires a stack effect",
                                node.id);
                }
                StackOp expected = StackOp::Push;
                switch (p.kind) {
                    case FrameStructureKind::PushEbp: expected = StackOp::Push; break;
                    case FrameStructureKind::PopEbp: expected = StackOp::Pop; break;
                    case FrameStructureKind::SubEspImm: expected = StackOp::SubEsp; break;
                    case FrameStructureKind::SetFrameBase: expected = StackOp::SetFrameBase; break;
                    case FrameStructureKind::RestoreStack: expected = StackOp::RestoreStack; break;
                }
                if (node.effects.stack->op != expected ||
                    node.effects.stack->width_bits != 32) {
                    return fail(error, "action.frame_shape",
                                "FrameStructure kind and stack effect disagree",
                                node.id);
                }
                if (p.kind == FrameStructureKind::PushEbp &&
                    (!p.push_is_reg || p.push_is_imm || p.push_reg != Gpr32::Ebp)) {
                    return fail(error, "action.frame_shape",
                                "PushEbp payload must record push ebp", node.id);
                }
                break;
            }
            case ActionKind::CalleeSavedSave:
            case ActionKind::CalleeSavedRestore: {
                const auto& p = std::get<CalleeSavedPayload>(node.payload);
                if (!is_callee_saved(p.reg)) {
                    return fail(error, "action.callee_saved_shape",
                                "CalleeSaved node register is not a "
                                "callee-saved GPR",
                                node.id);
                }
                break;
            }
            case ActionKind::CallArgPush: {
                const auto& p = std::get<CallArgPushPayload>(node.payload);
                if (p.width_bits != 32 || p.is_imm == p.is_reg ||
                    (p.is_reg && p.reg == Gpr32::Esp)) {
                    return fail(error, "action.callarg_shape",
                                "CallArgPush source/width shape is invalid",
                                node.id);
                }
                break;
            }
            case ActionKind::CallCleanup:
                break;
            case ActionKind::Nop: {
                const EffectSet& e = node.effects;
                if (!e.regs.empty() || !e.mems.empty() || e.flags_read != 0 ||
                    e.flags_written != 0 || e.flags_undefined != 0 ||
                    e.stack.has_value() || e.is_call || e.may_throw ||
                    e.unknown) {
                    return fail(error, "action.nop_shape",
                                "Nop must have no effects", node.id);
                }
                break;
            }
            case ActionKind::ZeroReg: {
                // The M1a branch was rejected above; reaching here means M1b.
                const auto& p = std::get<ZeroRegPayload>(node.payload);
                if (p.width_bits != 32 || p.dst == Gpr32::Esp ||
                    p.dst == Gpr32::Ebp) {
                    return fail(error, "action.zeroreg_shape",
                                "ZeroReg must be a 32-bit non-frame register",
                                node.id);
                }
                if (!node.inputs.empty()) {
                    return fail(error, "action.zeroreg_inputs",
                                "ZeroReg has no tracked inputs", node.id);
                }
                if (node.outputs.size() != 1 ||
                    node.outputs.front().kind != ValueKind::GuestGpr ||
                    node.outputs.front().gpr != p.dst ||
                    node.outputs.front().width_bits != 32 ||
                    node.outputs.front().byte_offset != 0) {
                    return fail(error, "action.zeroreg_outputs",
                                "ZeroReg output must be exactly the 32-bit "
                                "destination GPR",
                                node.id);
                }
                if (!node.requirements.empty()) {
                    return fail(error, "action.zeroreg_requirements",
                                "ZeroReg has no requirements", node.id);
                }
                const EffectSet& e = node.effects;
                if (e.mems.size() != 0 || e.flags_read != 0 ||
                    e.flags_written != 0 || e.flags_undefined != 0 ||
                    e.stack.has_value() || e.is_call || e.may_throw ||
                    e.unknown) {
                    return fail(error, "action.zeroreg_effects",
                                "ZeroReg may only write the destination "
                                "register",
                                node.id);
                }
                if (e.regs.size() != 1 || e.regs.front().gpr != p.dst ||
                    e.regs.front().width_bits != 32 ||
                    e.regs.front().byte_offset != 0 ||
                    !e.regs.front().write || e.regs.front().read ||
                    e.regs.front().clobber) {
                    return fail(error, "action.zeroreg_effects",
                                "ZeroReg effects must be one 32-bit write of "
                                "the destination",
                                node.id);
                }
                if (node.origin_nodes.empty()) {
                    return fail(error, "action.zeroreg_origin",
                                "Composite ZeroReg requires origin_nodes",
                                node.id);
                }
                for (const NodeId origin : node.origin_nodes) {
                    if (origin.value == 0) {
                        return fail(error, "action.zeroreg_origin",
                                    "origin_nodes contains NodeId 0",
                                    node.id);
                    }
                }
                if (!node.effect_proof.has_value() ||
                    node.effect_proof->kind !=
                        EffectProofKind::SafetyProof ||
                    node.effect_proof->detail.empty()) {
                    return fail(error, "action.zeroreg_proof",
                                "Composite ZeroReg requires a SafetyProof "
                                "effect_proof",
                                node.id);
                }
                if (node.sources.size() != 1) {
                    return fail(error, "action.zeroreg_source",
                                "M4 ZeroReg has exactly one source EA",
                                node.id);
                }
                break;
            }
            case ActionKind::AbiCall: {
                // The M1a branch was rejected above; reaching here means M1b.
                const auto& p = std::get<AbiCallPayload>(node.payload);
                if (node.sources.size() != 1 || p.call_ea == 0 ||
                    p.call_ea != node.sources.front().ea) {
                    return fail(error, "action.abicall_source",
                                "AbiCall must keep exactly the call source EA",
                                node.id);
                }
                if (p.target_ea == 0) {
                    return fail(error, "action.abicall_target",
                                "AbiCall direct target EA must be non-zero",
                                node.id);
                }
                bool reg_seen = false;
                for (std::size_t i = 0; i < p.args.size(); ++i) {
                    if (!valid_abi_call_arg(p.args[i], i, &reg_seen)) {
                        return fail(error, "action.abicall_arg",
                                    "AbiCall argument shape is invalid",
                                    node.id);
                    }
                }
                if (p.has_cleanup) {
                    if (p.cleanup_ea == 0) {
                        return fail(error, "action.abicall_cleanup",
                                    "AbiCall cleanup requires cleanup_ea",
                                    node.id);
                    }
                } else if (p.cleanup_ea != 0 || p.cleanup_bytes != 0) {
                    return fail(error, "action.abicall_cleanup",
                                "AbiCall without cleanup must not carry "
                                "cleanup metadata",
                                node.id);
                }
                if (p.result_gpr != Gpr32::Eax ||
                    p.result_width_bits != 32) {
                    return fail(error, "action.abicall_result",
                                "AbiCall result must be the 32-bit EAX return",
                                node.id);
                }
                if (!node.effects.is_call) {
                    return fail(error, "action.abicall_effect",
                                "AbiCall effects must keep the call effect",
                                node.id);
                }
                break;
            }
        }
    }

    // Node ownership by blocks.
    std::vector<std::optional<BlockId>> owner(program.nodes.size());
    for (std::size_t b = 0; b < program.blocks.size(); ++b) {
        const ActionBlock& block = program.blocks[b];
        const BlockId block_id{static_cast<u32>(b)};
        for (const NodeId node_id : block.nodes) {
            const auto it = node_index.find(node_id.value);
            if (it == node_index.end()) {
                return fail(error, "action.block_node_dangling",
                            "block references a missing node", node_id,
                            block_id);
            }
            if (owner[it->second].has_value()) {
                return fail(error, "action.node_multi_block",
                            "node appears in more than one block", node_id,
                            block_id);
            }
            owner[it->second] = block_id;
        }
    }
    for (std::size_t i = 0; i < program.nodes.size(); ++i) {
        if (!owner[i].has_value()) {
            return fail(error, "action.node_unattached",
                        "node is not attached to any block",
                        program.nodes[i].id);
        }
    }

    // Branch/Jump targets must be successors of the containing block.
    for (std::size_t b = 0; b < program.blocks.size(); ++b) {
        const ActionBlock& block = program.blocks[b];
        for (const NodeId node_id : block.nodes) {
            const auto it = node_index.find(node_id.value);
            if (it == node_index.end()) {
                continue;
            }
            const ActionNode& node = program.nodes[it->second];
            if (node.kind == ActionKind::Branch) {
                const auto& p = std::get<BranchPayload>(node.payload);
                if (!is_successor(block, p.target)) {
                    return fail(error, "action.branch_target",
                                "Branch target is not a successor of the "
                                "containing block",
                                node.id, BlockId{static_cast<u32>(b)});
                }
            } else if (node.kind == ActionKind::Jump) {
                const auto& p = std::get<JumpPayload>(node.payload);
                if (!is_successor(block, p.target)) {
                    return fail(error, "action.jump_target",
                                "Jump target is not a successor of the "
                                "containing block",
                                node.id, BlockId{static_cast<u32>(b)});
                }
            }
        }
    }

    return true;
}

}  // namespace age::engine::codegen::action
