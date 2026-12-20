// Module 03 M1a P1 MachineToAction (design-03-m1a-action-ir §4).
//
// Rule matching consumes only the already-validated FunctionAnalysis (cfg +
// ValidatedInsn = DecodedInsn + InsnEffects + facts). It never decodes,
// re-classifies, re-runs dataflow, validates instructions, resolves calls,
// consults ABI/FunctionTable/plan/out/emitter, or reads raw instruction bytes.
#include "codegen/action_extract.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "codegen/operand_shape.h"

namespace age::engine::codegen {

using namespace action;

namespace {

// Stable ordered rule ids (§4.3). The manifest rule_order and every RuleHit
// come from this single table.
constexpr const char* kRuleFrameStructure = "P1.Structural.FrameStructure";
constexpr const char* kRuleCalleeSavedSave = "P1.Structural.CalleeSavedSave";
constexpr const char* kRuleCalleeSavedRestore = "P1.Structural.CalleeSavedRestore";
constexpr const char* kRuleCallArgPush = "P1.Structural.CallArgPush";
constexpr const char* kRuleCallCleanup = "P1.Structural.CallCleanup";
constexpr const char* kRuleReturn = "P1.Structural.Return";
constexpr const char* kRuleCallSiteDirect = "P1.Structural.CallSite.Direct";
constexpr const char* kRuleCallSiteIndirect = "P1.Structural.CallSite.Indirect";
constexpr const char* kRuleOpaqueEhPush = "P1.Structural.Opaque.EhProloguePush";
constexpr const char* kRuleOpaqueStackPop = "P1.Structural.Opaque.StackPop";
constexpr const char* kRuleOpaqueStructuralOther = "P1.Structural.Opaque.Other";
constexpr const char* kRuleNop = "P1.Value.Nop";
constexpr const char* kRuleAddressOf = "P1.Value.AddressOf";
constexpr const char* kRuleOpaqueSegment = "P1.Value.Opaque.Segment";
constexpr const char* kRuleOpaqueFrameRegister = "P1.Value.Opaque.FrameRegister";
constexpr const char* kRuleAssign = "P1.Value.Assign";
constexpr const char* kRuleLoad = "P1.Value.Load";
constexpr const char* kRuleStore = "P1.Value.Store";
constexpr const char* kRuleIntOp = "P1.Value.IntOp";
constexpr const char* kRuleCompare = "P1.Value.Compare";
constexpr const char* kRuleBranch = "P1.Control.Branch";
constexpr const char* kRuleJump = "P1.Control.Jump";
constexpr const char* kRuleOpaqueUnsupportedMemory = "P1.Value.Opaque.UnsupportedMemory";
constexpr const char* kRuleOpaqueMemoryRmw = "P1.Value.Opaque.MemoryRmw";
constexpr const char* kRuleOpaqueWidth = "P1.Value.Opaque.Width";
constexpr const char* kRuleFallback = "P1.Fallback.Opaque";

constexpr const char* kRuleOrder[] = {
    kRuleFrameStructure,
    kRuleCalleeSavedSave,
    kRuleCalleeSavedRestore,
    kRuleCallArgPush,
    kRuleCallCleanup,
    kRuleReturn,
    kRuleCallSiteDirect,
    kRuleCallSiteIndirect,
    kRuleOpaqueEhPush,
    kRuleOpaqueStackPop,
    kRuleOpaqueStructuralOther,
    kRuleNop,
    kRuleAddressOf,
    kRuleOpaqueSegment,
    kRuleOpaqueFrameRegister,
    kRuleAssign,
    kRuleLoad,
    kRuleStore,
    kRuleIntOp,
    kRuleCompare,
    kRuleBranch,
    kRuleJump,
    kRuleOpaqueUnsupportedMemory,
    kRuleOpaqueMemoryRmw,
    kRuleOpaqueWidth,
    kRuleFallback,
};

u32 immediate_operand(const DecodedInsn& insn, u8 index) {
    if (index >= insn.operand_count) {
        return 0;
    }
    const Operand& op = insn.operands[index];
    if (op.kind != OperandKind::Imm) {
        return 0;
    }
    return static_cast<u32>(op.imm & 0xFFFFFFFFu);
}

bool gpr8_parent(const Operand& op, Gpr32* parent, u8* offset) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr8 ||
        op.width_bits != 8 || op.reg.index >= 8) {
        return false;
    }
    if (op.reg.index < 4) {
        *parent = static_cast<Gpr32>(op.reg.index);
        *offset = 0;
    } else {
        *parent = static_cast<Gpr32>(op.reg.index - 4);
        *offset = 1;
    }
    return true;
}

bool gpr32_operand(const Operand& op, Gpr32* gpr) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.width_bits != 32 || op.reg.index >= 8) {
        return false;
    }
    *gpr = static_cast<Gpr32>(op.reg.index);
    return true;
}

bool gpr8_operand(const Operand& op, Gpr32* gpr, u8* offset) {
    return gpr8_parent(op, gpr, offset);
}

bool abi_reg_to_gpr(abi::Reg reg, Gpr32* gpr) {
    switch (reg) {
        case abi::Reg::EAX:
        case abi::Reg::ECX:
        case abi::Reg::EDX:
        case abi::Reg::EBX:
        case abi::Reg::ESP:
        case abi::Reg::EBP:
        case abi::Reg::ESI:
        case abi::Reg::EDI:
            *gpr = static_cast<Gpr32>(static_cast<u8>(reg));
            return true;
        default:
            return false;
    }
}

MemoryKind to_memory_kind(ValidatedMemKind kind) {
    switch (kind) {
        case ValidatedMemKind::StackArg: return MemoryKind::StackArg;
        case ValidatedMemKind::StackLocal: return MemoryKind::StackLocal;
        case ValidatedMemKind::General: return MemoryKind::General;
        case ValidatedMemKind::FrameIndexed: return MemoryKind::FrameIndexed;
        case ValidatedMemKind::FrameOther: return MemoryKind::FrameOther;
        case ValidatedMemKind::Absolute: return MemoryKind::Absolute;
    }
    return MemoryKind::Unknown;
}

MemoryRef to_memory_ref(const ValidatedMemAccess& mem) {
    MemoryRef ref;
    ref.kind = to_memory_kind(mem.kind);
    ref.has_base = mem.has_base;
    ref.base = mem.base;
    ref.has_index = mem.has_index;
    ref.index = mem.index;
    ref.scale = mem.scale;
    ref.disp = mem.disp;
    ref.segment = mem.segment;
    ref.address_width_bits = 32;
    ref.width_bits = mem.width_bits;
    ref.read = mem.read;
    ref.write = mem.write;
    ref.is_lea_address = mem.is_lea_address;
    ref.is_call_target = mem.is_call_target;
    // Only a fixed EBP-relative slot with no index proves a non-aliasing
    // address shape here; everything else stays unknown.
    ref.may_alias_unknown = !((ref.kind == MemoryKind::StackArg ||
                               ref.kind == MemoryKind::StackLocal) &&
                              !ref.has_index && ref.has_base &&
                              ref.base == Gpr32::Ebp);
    return ref;
}

ValueRef make_gpr_value(Gpr32 gpr, u8 width_bits, u8 byte_offset) {
    ValueRef value;
    value.kind = ValueKind::GuestGpr;
    value.gpr = gpr;
    value.width_bits = width_bits;
    value.byte_offset = byte_offset;
    return value;
}

ValueRef make_imm_value(u32 imm, u8 width_bits) {
    ValueRef value;
    value.kind = ValueKind::Immediate;
    value.imm = imm;
    value.width_bits = width_bits;
    return value;
}

ValueRef make_mem_value(const MemoryRef& mem) {
    ValueRef value;
    value.kind = ValueKind::Memory;
    value.mem = mem;
    value.width_bits = mem.width_bits;
    return value;
}

ValueRef make_flags_value(FlagsMask flags) {
    ValueRef value;
    value.kind = ValueKind::Flags;
    value.flags = flags;
    value.width_bits = 32;
    return value;
}

ValueRef reg_value(const Operand& op) {
    ValueRef value;
    if (op.kind != OperandKind::Reg) {
        return value;
    }
    if (op.reg.cls == RegClass::Gpr32 && op.reg.index < 8) {
        return make_gpr_value(static_cast<Gpr32>(op.reg.index),
                              op.width_bits, 0);
    }
    Gpr32 parent = Gpr32::Eax;
    u8 offset = 0;
    if (gpr8_parent(op, &parent, &offset)) {
        return make_gpr_value(parent, 8, offset);
    }
    return value;
}

ValueRef imm_value(const Operand& op) {
    return make_imm_value(static_cast<u32>(op.imm & 0xFFFFFFFFu),
                          op.width_bits);
}

bool has_reg_effect(const InsnEffects& eff, Gpr32 gpr, u8 width_bits,
                    u8 byte_offset, bool read, bool write) {
    for (const ValidatedRegEffect& reg : eff.regs) {
        if (reg.gpr == gpr && reg.width_bits == width_bits &&
            reg.byte_offset == byte_offset && reg.read == read &&
            reg.write == write) {
            return true;
        }
    }
    return false;
}

bool has_reg_read(const InsnEffects& eff, Gpr32 gpr, u8 width_bits,
                  u8 byte_offset) {
    for (const ValidatedRegEffect& reg : eff.regs) {
        if (reg.gpr == gpr && reg.width_bits == width_bits &&
            reg.byte_offset == byte_offset && reg.read) {
            return true;
        }
    }
    return false;
}

void add_clobbers(EffectSet* effects, const abi::RegSet& regs) {
    const u32 mask = regs.mask();
    for (u8 i = 0; i < 8; ++i) {
        if ((mask & (u32{1} << i)) == 0) {
            continue;
        }
        RegEffect effect;
        effect.gpr = static_cast<Gpr32>(i);
        effect.width_bits = 32;
        effect.clobber = true;
        effects->regs.push_back(effect);
    }
}

// §3.3 projection: copy F1 effects verbatim, add only the structural stack /
// pop-write / push-read / call-clobber projections, and keep unknown effects
// unknown.
void project_effects(const ValidatedInsn& validated,
                     const CallSiteFact* call_fact, bool opaque,
                     EffectSet* out) {
    const InsnEffects& eff = validated;
    const DecodedInsn& insn = validated.insn;
    *out = EffectSet{};
    for (const ValidatedRegEffect& reg : eff.regs) {
        RegEffect effect;
        effect.gpr = reg.gpr;
        effect.width_bits = reg.width_bits;
        effect.byte_offset = reg.byte_offset;
        effect.read = reg.read;
        effect.write = reg.write;
        out->regs.push_back(effect);
    }
    if (eff.mem.has_value()) {
        out->mems.push_back(to_memory_ref(*eff.mem));
    } else if (eff.is_call && eff.call_target_mem.has_value()) {
        out->mems.push_back(to_memory_ref(*eff.call_target_mem));
    }
    out->flags_read = eff.flags.read;
    out->flags_written = eff.flags.written;
    out->flags_undefined = eff.flags.undefined;

    if (eff.is_push) {
        StackEffect stack;
        stack.op = StackOp::Push;
        stack.width_bits = 32;
        stack.imm = eff.push_imm ? eff.push_imm_value : 0;
        out->stack = stack;
        if (eff.push_reg &&
            !has_reg_read(eff, eff.push_reg_index, 32, 0)) {
            RegEffect read;
            read.gpr = eff.push_reg_index;
            read.width_bits = 32;
            read.read = true;
            out->regs.push_back(read);
        }
    } else if (eff.is_pop) {
        StackEffect stack;
        stack.op = StackOp::Pop;
        stack.width_bits = 32;
        out->stack = stack;
        if (!has_reg_effect(eff, eff.pop_reg_index, 32, 0, false, true)) {
            RegEffect write;
            write.gpr = eff.pop_reg_index;
            write.width_bits = 32;
            write.write = true;
            out->regs.push_back(write);
        }
    } else if (eff.is_sub_esp_imm) {
        StackEffect stack;
        stack.op = StackOp::SubEsp;
        stack.width_bits = 32;
        stack.imm = immediate_operand(insn, 1);
        out->stack = stack;
    } else if (eff.is_add_esp_imm) {
        StackEffect stack;
        stack.op = StackOp::AddEsp;
        stack.width_bits = 32;
        stack.imm = immediate_operand(insn, 1);
        out->stack = stack;
    } else if (eff.is_mov_ebp_esp) {
        StackEffect stack;
        stack.op = StackOp::SetFrameBase;
        stack.width_bits = 32;
        out->stack = stack;
    } else if (eff.is_mov_esp_ebp) {
        StackEffect stack;
        stack.op = StackOp::RestoreStack;
        stack.width_bits = 32;
        out->stack = stack;
    } else if (eff.structure == StructuralKind::Leave) {
        StackEffect stack;
        stack.op = StackOp::Leave;
        stack.width_bits = 32;
        out->stack = stack;
    }

    if (eff.is_call) {
        out->is_call = true;
        if (call_fact != nullptr) {
            add_clobbers(out, call_fact->caller_saved_writes);
        }
    }
    out->unknown = opaque || eff.is_call;
    bool memory_access = false;
    for (const MemoryRef& mem : out->mems) {
        if (mem.read || mem.write) {
            memory_access = true;
        }
    }
    out->may_throw = memory_access || eff.is_call || eff.is_push ||
                     eff.is_pop || opaque;
}

bool build_call_payload(const ValidatedInsn& validated,
                        const CallSiteFact& fact, CallSitePayload* payload,
                        std::string* error) {
    *payload = CallSitePayload{};
    payload->fact.call_ea = fact.ea;
    payload->has_cleanup = fact.has_cleanup;
    payload->cleanup_bytes = fact.cleanup_bytes;
    payload->caller_saved_writes = fact.caller_saved_writes;
    switch (fact.kind) {
        case CallTargetKind::Direct:
            payload->target_form = CallTargetForm::Direct;
            payload->target_ea = fact.target_ea;
            return true;
        case CallTargetKind::Register:
            payload->target_form = CallTargetForm::Register;
            payload->target_reg_abs_source = fact.target_reg_abs_source;
            if (!abi_reg_to_gpr(fact.target_reg, &payload->target_reg)) {
                *error = "register call fact target is not a GPR";
                return false;
            }
            return true;
        case CallTargetKind::Memory: {
            payload->target_form = CallTargetForm::Memory;
            if (validated.call_target_mem.has_value()) {
                payload->target_mem = to_memory_ref(*validated.call_target_mem);
            } else {
                MemoryRef mem;
                mem.kind = MemoryKind::Unknown;
                mem.has_base = fact.target_has_base;
                if (mem.has_base) {
                    if (!abi_reg_to_gpr(fact.target_base, &mem.base)) {
                        *error = "memory call fact base is not a GPR";
                        return false;
                    }
                }
                mem.has_index = fact.target_has_index;
                if (mem.has_index) {
                    if (!abi_reg_to_gpr(fact.target_index, &mem.index)) {
                        *error = "memory call fact index is not a GPR";
                        return false;
                    }
                    mem.scale = fact.target_scale;
                }
                mem.disp = fact.target_disp;
                mem.width_bits = 32;
                mem.address_width_bits = 32;
                mem.is_call_target = true;
                mem.may_alias_unknown = true;
                payload->target_mem = mem;
            }
            payload->target_mem.is_call_target = true;
            return true;
        }
    }
    *error = "call fact target kind is invalid";
    return false;
}

void fill_inputs_outputs(ActionNode* node, const InsnEffects& eff,
                         const CallSiteFact* call_fact) {
    switch (node->kind) {
        case ActionKind::Assign: {
            const auto& p = std::get<AssignPayload>(node->payload);
            node->outputs.push_back(
                make_gpr_value(p.dst, p.dst_width_bits, p.dst_byte_offset));
            if (p.source_is_imm) {
                node->inputs.push_back(make_imm_value(p.imm, p.src_width_bits));
            } else {
                node->inputs.push_back(
                    make_gpr_value(p.src, p.src_width_bits, p.src_byte_offset));
            }
            break;
        }
        case ActionKind::Load: {
            const auto& p = std::get<LoadPayload>(node->payload);
            node->outputs.push_back(
                make_gpr_value(p.dst, p.dst_width_bits, p.dst_byte_offset));
            node->inputs.push_back(make_mem_value(p.mem));
            break;
        }
        case ActionKind::Store: {
            const auto& p = std::get<StorePayload>(node->payload);
            node->inputs.push_back(make_mem_value(p.mem));
            if (p.source_is_imm) {
                node->inputs.push_back(make_imm_value(p.imm, p.src_width_bits));
            } else {
                node->inputs.push_back(
                    make_gpr_value(p.src, p.src_width_bits, p.src_byte_offset));
            }
            break;
        }
        case ActionKind::IntOp: {
            const auto& p = std::get<IntOpPayload>(node->payload);
            if (p.destination_read) {
                node->inputs.push_back(make_gpr_value(p.dst, p.width_bits, 0));
            }
            if (p.has_source) {
                if (p.source.kind == ValueKind::GuestGpr) {
                    if (has_reg_read(eff, p.source.gpr, p.source.width_bits,
                                     p.source.byte_offset)) {
                        node->inputs.push_back(p.source);
                    }
                } else {
                    node->inputs.push_back(p.source);
                }
            }
            node->outputs.push_back(
                make_gpr_value(p.dst, p.width_bits, 0));
            break;
        }
        case ActionKind::Compare: {
            const auto& p = std::get<ComparePayload>(node->payload);
            node->inputs.push_back(p.lhs);
            if (p.rhs.kind != ValueKind::GuestGpr ||
                has_reg_read(eff, p.rhs.gpr, p.rhs.width_bits,
                             p.rhs.byte_offset)) {
                node->inputs.push_back(p.rhs);
            }
            break;
        }
        case ActionKind::AddressOf: {
            const auto& p = std::get<AddressOfPayload>(node->payload);
            node->outputs.push_back(
                make_gpr_value(p.dst, p.width_bits, 0));
            node->inputs.push_back(make_mem_value(p.address));
            break;
        }
        case ActionKind::Branch: {
            const auto& p = std::get<BranchPayload>(node->payload);
            node->inputs.push_back(make_flags_value(p.flags_read));
            break;
        }
        case ActionKind::CallSite: {
            const auto& p = std::get<CallSitePayload>(node->payload);
            if (call_fact != nullptr) {
                for (const CallArgFact& arg : call_fact->args) {
                    if (arg.kind == CallArgFact::Kind::Gpr) {
                        node->inputs.push_back(make_gpr_value(arg.gpr, 32, 0));
                    } else if (arg.kind == CallArgFact::Kind::StackArg) {
                        MemoryRef mem;
                        mem.kind = MemoryKind::StackArg;
                        mem.has_base = true;
                        mem.base = Gpr32::Ebp;
                        mem.disp = arg.stack_disp;
                        mem.width_bits = arg.width_bits;
                        mem.read = true;
                        mem.may_alias_unknown = false;
                        node->inputs.push_back(make_mem_value(mem));
                    } else {
                        node->inputs.push_back(make_imm_value(arg.imm, 32));
                    }
                }
            }
            if (p.target_form == CallTargetForm::Register) {
                node->inputs.push_back(make_gpr_value(p.target_reg, 32, 0));
            } else if (p.target_form == CallTargetForm::Memory) {
                node->inputs.push_back(make_mem_value(p.target_mem));
            }
            break;
        }
        case ActionKind::FrameStructure: {
            const auto& p = std::get<FrameStructurePayload>(node->payload);
            if (p.kind == FrameStructureKind::PushEbp && p.push_is_reg) {
                node->inputs.push_back(make_gpr_value(p.push_reg, 32, 0));
            }
            break;
        }
        case ActionKind::CalleeSavedSave: {
            const auto& p = std::get<CalleeSavedPayload>(node->payload);
            node->inputs.push_back(make_gpr_value(p.reg, 32, 0));
            break;
        }
        case ActionKind::CalleeSavedRestore: {
            const auto& p = std::get<CalleeSavedPayload>(node->payload);
            node->outputs.push_back(make_gpr_value(p.reg, 32, 0));
            break;
        }
        case ActionKind::CallArgPush: {
            const auto& p = std::get<CallArgPushPayload>(node->payload);
            if (p.is_imm) {
                node->inputs.push_back(make_imm_value(p.imm, p.width_bits));
            } else if (p.is_reg) {
                node->inputs.push_back(make_gpr_value(p.reg, p.width_bits, 0));
            } else if (p.is_mem) {
                node->inputs.push_back(make_mem_value(p.mem));
            }
            break;
        }
        case ActionKind::Jump:
        case ActionKind::Return:
        case ActionKind::Opaque:
        case ActionKind::CallCleanup:
        case ActionKind::Nop:
        case ActionKind::AbiCall:
            break;
    }
}

struct ExtractionContext {
    const std::map<guest_ea, BlockId>* block_by_begin = nullptr;
    const std::map<guest_ea, u32>* push_stack_off = nullptr;
    const std::map<guest_ea, const CallSiteFact*>* call_by_ea = nullptr;
};

struct NodeBuildOutcome {
    bool ok = false;
    ActionNode node;
    RuleId rule;
    std::string reason_code;
    std::string error_code;
    std::string error_reason;
};

NodeBuildOutcome build_node(const ExtractionContext& ctx,
                            const ValidatedInsn& validated, NodeId id) {
    const InsnEffects& eff = validated;
    const DecodedInsn& insn = validated.insn;
    const Op op = insn.op;
    NodeBuildOutcome out;
    ActionNode node;
    node.id = id;
    node.sources.push_back(SourceRef{insn.ea, insn.length});

    auto fail = [&](const char* code, std::string reason) {
        out.ok = false;
        out.error_code = code;
        out.error_reason = std::move(reason);
        return out;
    };

    ActionKind kind = ActionKind::Opaque;
    const char* rule = nullptr;
    bool matched = false;
    const CallSiteFact* call_fact = nullptr;

    auto set_memory_opaque = [&](OpaqueReason reason, const char* rule_id) {
        OpaquePayload payload;
        payload.reason = reason;
        payload.op = op;
        payload.structure = eff.structure;
        node.payload = payload;
        kind = ActionKind::Opaque;
        rule = rule_id;
        matched = true;
    };
    auto is_supported_mem_kind = [](ValidatedMemKind mem_kind) {
        return mem_kind == ValidatedMemKind::StackArg ||
               mem_kind == ValidatedMemKind::StackLocal ||
               mem_kind == ValidatedMemKind::General;
    };

    // 0. No-op hints: the stack-alignment form and the function-entry
    // MSVC hotpatch nop share the existing Nop rule/payload.
    if (!matched && (eff.is_lea_esp_noop || eff.is_hotpatch_nop)) {
        node.payload = NopPayload{};
        kind = ActionKind::Nop;
        rule = kRuleNop;
        matched = true;
    }

    // 1. Frame-structure forms.
    if (!matched && eff.role == InsnRole::Structural &&
        (eff.structure == StructuralKind::PushEbp ||
         eff.structure == StructuralKind::SetFrameBase ||
         eff.structure == StructuralKind::RestoreStack ||
         eff.structure == StructuralKind::SubEspImm ||
         eff.structure == StructuralKind::PopEbp ||
         eff.structure == StructuralKind::Leave)) {
        FrameStructurePayload payload;
        switch (eff.structure) {
            case StructuralKind::PushEbp:
                payload.kind = FrameStructureKind::PushEbp;
                break;
            case StructuralKind::SetFrameBase:
                payload.kind = FrameStructureKind::SetFrameBase;
                break;
            case StructuralKind::RestoreStack:
                payload.kind = FrameStructureKind::RestoreStack;
                break;
            case StructuralKind::SubEspImm:
                payload.kind = FrameStructureKind::SubEspImm;
                break;
            case StructuralKind::PopEbp:
                payload.kind = FrameStructureKind::PopEbp;
                break;
            case StructuralKind::Leave:
                payload.kind = FrameStructureKind::Leave;
                break;
            default:
                break;
        }
        if (eff.structure == StructuralKind::PushEbp) {
            payload.push_is_imm = eff.push_imm;
            payload.push_imm_value = eff.push_imm_value;
            payload.push_is_reg = eff.push_reg;
            payload.push_reg = eff.push_reg_index;
        }
        if (eff.structure == StructuralKind::SubEspImm) {
            payload.imm = immediate_operand(insn, 1);
        }
        node.payload = payload;
        kind = ActionKind::FrameStructure;
        rule = kRuleFrameStructure;
        matched = true;
    }
    // 2. Callee-saved save.
    if (!matched && eff.structure == StructuralKind::PushCalleeSaved) {
        CalleeSavedPayload payload;
        payload.reg = eff.push_reg_index;
        node.payload = payload;
        kind = ActionKind::CalleeSavedSave;
        rule = kRuleCalleeSavedSave;
        matched = true;
    }
    // 3. Callee-saved restore.
    if (!matched && eff.structure == StructuralKind::PopCalleeSaved) {
        CalleeSavedPayload payload;
        payload.reg = eff.pop_reg_index;
        node.payload = payload;
        kind = ActionKind::CalleeSavedRestore;
        rule = kRuleCalleeSavedRestore;
        matched = true;
    }
    // 4. Call argument push (consumed or not).
    if (!matched && eff.structure == StructuralKind::PushCallArg) {
        CallArgPushPayload payload;
        payload.is_imm = eff.push_imm;
        payload.imm = eff.push_imm_value;
        payload.is_reg = eff.push_reg;
        payload.reg = eff.push_reg_index;
        if (eff.mem.has_value()) {
            payload.is_mem = true;
            payload.mem = to_memory_ref(*eff.mem);
        }
        payload.width_bits = 32;
        const auto it = ctx.push_stack_off->find(insn.ea);
        if (it != ctx.push_stack_off->end()) {
            payload.stack_off = it->second;
        }
        node.payload = payload;
        kind = ActionKind::CallArgPush;
        rule = kRuleCallArgPush;
        matched = true;
    }
    // 5. Caller cleanup / unclaimed add esp,imm.
    if (!matched && (eff.structure == StructuralKind::AddEspImm ||
                     (eff.structure == StructuralKind::None &&
                      eff.is_add_esp_imm))) {
        CallCleanupPayload payload;
        payload.imm_bytes = immediate_operand(insn, 1);
        node.payload = payload;
        kind = ActionKind::CallCleanup;
        rule = kRuleCallCleanup;
        matched = true;
    }
    // 6. Return.
    if (!matched && (eff.structure == StructuralKind::Ret ||
                     eff.structure == StructuralKind::RetImm)) {
        ReturnPayload payload;
        if (insn.operand_count == 1 && insn.operands[0].kind == OperandKind::Imm) {
            payload.ret_imm_bytes =
                static_cast<u16>(insn.operands[0].imm & 0xFFFFu);
        }
        node.payload = payload;
        kind = ActionKind::Return;
        rule = kRuleReturn;
        matched = true;
    }
    // 7/8. Call sites.
    if (!matched && ((eff.structure == StructuralKind::CallDirect) ||
                     (eff.structure == StructuralKind::None && eff.is_call))) {
        const auto it = ctx.call_by_ea->find(insn.ea);
        if (it == ctx.call_by_ea->end()) {
            return fail("p1.call_fact_missing",
                        "an is_call instruction has no CallSiteFact");
        }
        call_fact = it->second;
        CallSitePayload payload;
        std::string error;
        if (!build_call_payload(validated, *call_fact, &payload, &error)) {
            return fail("p1.call_fact_invalid", std::move(error));
        }
        node.payload = payload;
        kind = ActionKind::CallSite;
        rule = eff.structure == StructuralKind::CallDirect
                   ? kRuleCallSiteDirect
                   : kRuleCallSiteIndirect;
        matched = true;
    }
    // 9. EH prologue / structural push (structure None).
    if (!matched && eff.structure == StructuralKind::None && eff.is_push) {
        set_memory_opaque(OpaqueReason::EhStructuralForm, kRuleOpaqueEhPush);
    }
    // 10. Non-EBP/non-callee pop.
    if (!matched && eff.structure == StructuralKind::None && eff.is_pop) {
        set_memory_opaque(OpaqueReason::StackPopToValue, kRuleOpaqueStackPop);
    }
    // 11. Any other structural form.
    if (!matched && eff.role == InsnRole::Structural &&
        eff.structure == StructuralKind::None) {
        set_memory_opaque(OpaqueReason::UnsupportedStructuralForm,
                          kRuleOpaqueStructuralOther);
    }
    // 12. Nop.
    if (!matched && eff.role == InsnRole::Direct && op == Op::Nop) {
        node.payload = NopPayload{};
        kind = ActionKind::Nop;
        rule = kRuleNop;
        matched = true;
    }
    // 13. LEA -> AddressOf (never a memory read).
    if (!matched && eff.role == InsnRole::Direct && eff.is_lea) {
        if (!eff.mem.has_value()) {
            return fail("p1.lea_memory_missing",
                        "LEA has no validated address memory");
        }
        AddressOfPayload payload;
        payload.dst = eff.lea_dst;
        payload.width_bits = 32;
        payload.address = to_memory_ref(*eff.mem);
        payload.address.is_lea_address = true;
        node.payload = payload;
        kind = ActionKind::AddressOf;
        rule = kRuleAddressOf;
        matched = true;
    }
    // 14. fs:[0] moves.
    if (!matched && eff.role == InsnRole::Direct && eff.is_fs0) {
        set_memory_opaque(OpaqueReason::SegmentAccessForm, kRuleOpaqueSegment);
    }
    // 15. Frame-register value forms.
    if (!matched && eff.role == InsnRole::Direct &&
        (eff.is_mov_reg_esp || eff.is_mov_mem_ebp_esp || eff.is_xor_ebp)) {
        set_memory_opaque(OpaqueReason::FrameRegisterValue,
                          kRuleOpaqueFrameRegister);
    }
    // 16/17/18. Mov assign/load/store (current supported shapes).
    if (!matched && op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        Gpr32 dst32 = Gpr32::Eax;
        Gpr32 dst8 = Gpr32::Eax;
        u8 dst8_off = 0;
        const bool dst_is_gpr32 = gpr32_operand(dst, &dst32);
        const bool dst_is_gpr8 = gpr8_operand(dst, &dst8, &dst8_off);
        Gpr32 src32 = Gpr32::Eax;
        Gpr32 src8 = Gpr32::Eax;
        u8 src8_off = 0;
        const bool src_is_gpr32 = gpr32_operand(src, &src32);
        const bool src_is_gpr8 = gpr8_operand(src, &src8, &src8_off);
        const bool src_is_imm32 =
            src.kind == OperandKind::Imm && src.width_bits == 32 &&
            !src.imm_relative;
        const bool src_is_imm8 =
            src.kind == OperandKind::Imm && src.width_bits == 8 &&
            !src.imm_relative;
        // 16. Assign.
        if (dst.kind == OperandKind::Reg &&
            ((dst_is_gpr32 && (src_is_gpr32 || src_is_imm32)) ||
             (dst_is_gpr8 && (src_is_gpr8 || src_is_imm8)))) {
            AssignPayload payload;
            if (dst_is_gpr32) {
                payload.dst = dst32;
                payload.dst_width_bits = 32;
                payload.dst_byte_offset = 0;
            } else {
                payload.dst = dst8;
                payload.dst_width_bits = 8;
                payload.dst_byte_offset = dst8_off;
            }
            if (src.kind == OperandKind::Imm) {
                payload.source_is_imm = true;
                payload.imm = static_cast<u32>(src.imm & 0xFFFFFFFFu);
                payload.src_width_bits = src.width_bits;
            } else if (src_is_gpr32) {
                payload.source_is_imm = false;
                payload.src = src32;
                payload.src_width_bits = 32;
                payload.src_byte_offset = 0;
            } else {
                payload.source_is_imm = false;
                payload.src = src8;
                payload.src_width_bits = 8;
                payload.src_byte_offset = src8_off;
            }
            node.payload = payload;
            kind = ActionKind::Assign;
            rule = kRuleAssign;
            matched = true;
        }
        // 17. Load.
        if (!matched && dst.kind == OperandKind::Reg &&
            (dst_is_gpr32 || dst_is_gpr8) && src.kind == OperandKind::Mem &&
            eff.mem.has_value() && is_supported_mem_kind(eff.mem->kind) &&
            (eff.mem->width_bits == 32 || eff.mem->width_bits == 8) &&
            eff.mem->width_bits == dst.width_bits) {
            LoadPayload payload;
            if (dst_is_gpr32) {
                payload.dst = dst32;
                payload.dst_width_bits = 32;
                payload.dst_byte_offset = 0;
            } else {
                payload.dst = dst8;
                payload.dst_width_bits = 8;
                payload.dst_byte_offset = dst8_off;
            }
            payload.mem = to_memory_ref(*eff.mem);
            node.payload = payload;
            kind = ActionKind::Load;
            rule = kRuleLoad;
            matched = true;
        }
        // 18. Store.
        if (!matched && dst.kind == OperandKind::Mem && eff.mem.has_value()) {
            const bool supported_local =
                eff.mem->kind == ValidatedMemKind::StackLocal &&
                (eff.mem->width_bits == 32 || eff.mem->width_bits == 8);
            const bool supported_general =
                eff.mem->kind == ValidatedMemKind::General &&
                eff.mem->width_bits == 32 &&
                v2_memory_write_operand(insn.operands[0]) &&
                v2_memory_write_source_operand(insn.operands[1]);
            if (supported_local || supported_general) {
                StorePayload payload;
                payload.mem = to_memory_ref(*eff.mem);
                if (src.kind == OperandKind::Imm) {
                    payload.source_is_imm = true;
                    payload.imm = static_cast<u32>(src.imm & 0xFFFFFFFFu);
                    payload.src_width_bits = src.width_bits;
                } else if (src_is_gpr32) {
                    payload.source_is_imm = false;
                    payload.src = src32;
                    payload.src_width_bits = 32;
                    payload.src_byte_offset = 0;
                } else if (src_is_gpr8) {
                    payload.source_is_imm = false;
                    payload.src = src8;
                    payload.src_width_bits = 8;
                    payload.src_byte_offset = src8_off;
                }
                node.payload = payload;
                kind = ActionKind::Store;
                rule = kRuleStore;
                matched = true;
            }
        }
    }
    // 19. IntOp (32-bit only; no 8-bit IntOp exists).
    if (!matched) {
        const bool is_binary =
            op == Op::Add || op == Op::Sub || op == Op::And || op == Op::Or ||
            op == Op::Xor || op == Op::Sbb;
        const bool is_inc = op == Op::Inc;
        const bool is_shift = op == Op::Sar || op == Op::Shr;
        if ((is_binary || is_inc || is_shift) && insn.operand_count >= 1 &&
            insn.operands[0].kind == OperandKind::Reg) {
            Gpr32 dst32 = Gpr32::Eax;
            const bool dst_is_gpr32 = gpr32_operand(insn.operands[0], &dst32);
            if (dst_is_gpr32) {
                bool source_ok = true;
                if (is_shift) {
                    source_ok = insn.operand_count == 2 &&
                                insn.operands[1].kind == OperandKind::Imm &&
                                insn.operands[1].imm_width_bits == 8;
                } else if (is_binary) {
                    if (insn.operand_count != 2) {
                        source_ok = false;
                    } else {
                        const Operand& src = insn.operands[1];
                        if (src.kind == OperandKind::Imm) {
                            source_ok = src.width_bits == 32 && !src.imm_relative;
                        } else if (src.kind == OperandKind::Reg) {
                            Gpr32 src32 = Gpr32::Eax;
                            source_ok = gpr32_operand(src, &src32);
                        } else if (src.kind == OperandKind::Mem) {
                            source_ok = eff.mem.has_value() &&
                                        is_supported_mem_kind(eff.mem->kind) &&
                                        eff.mem->width_bits == 32;
                        } else {
                            source_ok = false;
                        }
                    }
                } else {
                    source_ok = insn.operand_count == 1;
                }
                if (source_ok) {
                    IntOpPayload payload;
                    switch (op) {
                        case Op::Add: payload.op = IntOpKind::Add; break;
                        case Op::Sub: payload.op = IntOpKind::Sub; break;
                        case Op::And: payload.op = IntOpKind::And; break;
                        case Op::Or: payload.op = IntOpKind::Or; break;
                        case Op::Xor: payload.op = IntOpKind::Xor; break;
                        case Op::Sbb: payload.op = IntOpKind::SubBorrow; break;
                        case Op::Inc: payload.op = IntOpKind::Inc; break;
                        case Op::Sar: payload.op = IntOpKind::Sar; break;
                        case Op::Shr: payload.op = IntOpKind::Shr; break;
                        default: break;
                    }
                    payload.dst = dst32;
                    payload.width_bits = 32;
                    payload.destination_read = has_reg_read(eff, dst32, 32, 0);
                    payload.has_source = !is_inc;
                    if (payload.has_source) {
                        const Operand& src = insn.operands[1];
                        if (src.kind == OperandKind::Reg) {
                            payload.source = reg_value(src);
                        } else if (src.kind == OperandKind::Imm) {
                            payload.source = imm_value(src);
                        } else if (src.kind == OperandKind::Mem &&
                                   eff.mem.has_value()) {
                            payload.source =
                                make_mem_value(to_memory_ref(*eff.mem));
                        }
                    }
                    node.payload = payload;
                    kind = ActionKind::IntOp;
                    rule = kRuleIntOp;
                    matched = true;
                }
            }
        }
    }
    // 20. Compare (Cmp/Test) incl. 8-bit; 16-bit test is left for rule 25.
    if (!matched && (op == Op::Cmp || op == Op::Test) &&
        !eff.is_16bit_test && insn.operand_count == 2 &&
        insn.operands[0].kind == OperandKind::Reg) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        Gpr32 lhs32 = Gpr32::Eax;
        Gpr32 lhs8 = Gpr32::Eax;
        u8 lhs8_off = 0;
        const bool dst_is_gpr32 = gpr32_operand(dst, &lhs32);
        const bool dst_is_gpr8 = gpr8_operand(dst, &lhs8, &lhs8_off);
        if (dst_is_gpr32 || dst_is_gpr8) {
            const u8 width = dst_is_gpr32 ? 32 : 8;
            Gpr32 rhs32 = Gpr32::Eax;
            Gpr32 rhs8 = Gpr32::Eax;
            u8 rhs8_off = 0;
            bool source_ok = false;
            if (src.kind == OperandKind::Reg) {
                if (width == 32) {
                    source_ok = gpr32_operand(src, &rhs32);
                } else {
                    source_ok = gpr8_operand(src, &rhs8, &rhs8_off);
                }
            } else if (src.kind == OperandKind::Imm) {
                source_ok = src.width_bits == width && !src.imm_relative;
            } else if (src.kind == OperandKind::Mem) {
                source_ok = eff.mem.has_value() &&
                            is_supported_mem_kind(eff.mem->kind) &&
                            eff.mem->width_bits == width;
            }
            if (source_ok) {
                ComparePayload payload;
                payload.kind = op == Op::Cmp ? CompareKind::Cmp
                                             : CompareKind::Test;
                payload.width_bits = width;
                if (dst_is_gpr32) {
                    payload.lhs = make_gpr_value(lhs32, 32, 0);
                } else {
                    payload.lhs = make_gpr_value(lhs8, 8, lhs8_off);
                }
                if (src.kind == OperandKind::Reg) {
                    if (width == 32) {
                        payload.rhs = make_gpr_value(rhs32, 32, 0);
                    } else {
                        payload.rhs = make_gpr_value(rhs8, 8, rhs8_off);
                    }
                } else if (src.kind == OperandKind::Imm) {
                    payload.rhs = imm_value(src);
                } else {
                    payload.rhs = make_mem_value(to_memory_ref(*eff.mem));
                }
                node.payload = payload;
                kind = ActionKind::Compare;
                rule = kRuleCompare;
                matched = true;
            }
        }
    }
    // 21. Conditional branch.
    if (!matched && op == Op::Jcc) {
        if (!insn.branch_target.has_value()) {
            return fail("p1.branch_target_missing",
                        "jcc has no decoded branch target");
        }
        const auto it = ctx.block_by_begin->find(*insn.branch_target);
        if (it == ctx.block_by_begin->end()) {
            return fail("p1.branch_target_unmapped",
                        "jcc target is not a CFG block begin");
        }
        BranchPayload payload;
        payload.cond = insn.cond;
        payload.flags_read = eff.flags.read;
        payload.target = it->second;
        node.payload = payload;
        kind = ActionKind::Branch;
        rule = kRuleBranch;
        matched = true;
    }
    // 22. Direct jump; an indirect tail jmp has no concrete target and is kept
    // as Opaque for the P6 support gate (dynamic tail-call lowering is not
    // implemented).
    if (!matched && op == Op::Jmp && !insn.branch_target.has_value()) {
        set_memory_opaque(OpaqueReason::UnsupportedStructuralForm,
                          kRuleOpaqueStructuralOther);
    }
    // 22b. Direct jump.
    if (!matched && op == Op::Jmp) {
        if (!insn.branch_target.has_value()) {
            return fail("p1.jump_target_missing",
                        "jmp has no decoded branch target");
        }
        const auto it = ctx.block_by_begin->find(*insn.branch_target);
        if (it == ctx.block_by_begin->end()) {
            return fail("p1.jump_target_unmapped",
                        "jmp target is not a CFG block begin");
        }
        JumpPayload payload;
        payload.target = it->second;
        node.payload = payload;
        kind = ActionKind::Jump;
        rule = kRuleJump;
        matched = true;
    }
    // 23. Unsupported memory forms accepted by F1.
    if (!matched) {
        const bool is_mov = op == Op::Mov && insn.operand_count == 2;
        const bool is_binary = op == Op::Add || op == Op::Sub ||
                               op == Op::And || op == Op::Or ||
                               op == Op::Xor || op == Op::Sbb ||
                               op == Op::Cmp || op == Op::Test;
        if (is_mov && (insn.operands[0].kind == OperandKind::Mem ||
                       insn.operands[1].kind == OperandKind::Mem)) {
            OpaqueReason reason = OpaqueReason::UnsupportedMemoryAddressForm;
            if (insn.operands[0].kind == OperandKind::Mem &&
                eff.mem.has_value() && eff.mem->width_bits == 8 &&
                eff.mem->kind != ValidatedMemKind::StackLocal) {
                reason = OpaqueReason::UnsupportedWidth;
            }
            set_memory_opaque(reason, kRuleOpaqueUnsupportedMemory);
        } else if (is_binary && insn.operand_count == 2) {
            const bool compare_only = op == Op::Cmp || op == Op::Test;
            if (insn.operands[0].kind == OperandKind::Mem) {
                const bool rmw = !compare_only && eff.mem.has_value() &&
                                 eff.mem->read && eff.mem->write;
                if (!rmw) {
                    set_memory_opaque(
                        OpaqueReason::UnsupportedMemoryAddressForm,
                        kRuleOpaqueUnsupportedMemory);
                }
            } else if (insn.operands[1].kind == OperandKind::Mem &&
                       eff.mem.has_value() &&
                       !is_supported_mem_kind(eff.mem->kind)) {
                set_memory_opaque(OpaqueReason::UnsupportedMemoryAddressForm,
                                  kRuleOpaqueUnsupportedMemory);
            }
        }
    }
    // 24. Binary memory read-modify-write.
    if (!matched) {
        const bool is_binary = op == Op::Add || op == Op::Sub ||
                               op == Op::And || op == Op::Or ||
                               op == Op::Xor || op == Op::Sbb;
        if (is_binary && insn.operand_count == 2 &&
            insn.operands[0].kind == OperandKind::Mem &&
            eff.mem.has_value() && eff.mem->read && eff.mem->write) {
            set_memory_opaque(OpaqueReason::MemoryReadModifyWrite,
                              kRuleOpaqueMemoryRmw);
        }
    }
    // 25. Width-mismatch forms (the only F1-accepted one is 16-bit test).
    if (!matched) {
        if (eff.is_16bit_test) {
            set_memory_opaque(OpaqueReason::UnsupportedWidth, kRuleOpaqueWidth);
        } else if (insn.operand_count >= 1 &&
                   insn.operands[0].kind == OperandKind::Reg &&
                   insn.operands[0].width_bits != 32 &&
                   insn.operands[0].width_bits != 8) {
            set_memory_opaque(OpaqueReason::UnsupportedWidth, kRuleOpaqueWidth);
        }
    }
    // 26. Total fallback: F1 accepted but no typed rule matched.
    if (!matched) {
        set_memory_opaque(OpaqueReason::NoExtractionRule, kRuleFallback);
    }

    node.kind = kind;
    project_effects(validated, call_fact, kind == ActionKind::Opaque,
                    &node.effects);
    fill_inputs_outputs(&node, eff, call_fact);

    out.ok = true;
    out.rule = rule;
    if (kind == ActionKind::Opaque) {
        out.reason_code = opaque_reason_name(
            std::get<OpaquePayload>(node.payload).reason);
    } else {
        out.reason_code = action_kind_name(kind);
    }
    out.node = std::move(node);
    return out;
}

P1ExtractionResult failure_result(guest_ea function_ea, const char* code,
                                  const char* form, std::string reason,
                                  std::optional<guest_ea> insn_ea = std::nullopt) {
    P1ExtractionResult result;
    result.ok = false;
    result.changed = false;
    PassDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.form = form;
    diagnostic.reason = std::move(reason);
    diagnostic.function_ea = function_ea;
    diagnostic.insn_ea = insn_ea;
    diagnostic.pass = std::string(kPassP1MachineToAction);
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

bool same_mem_operand(const MemOperand& a, const MemOperand& b) {
    return a.has_base == b.has_base && a.base == b.base &&
           a.has_index == b.has_index && a.index == b.index &&
           a.scale == b.scale && a.has_disp == b.has_disp &&
           a.disp == b.disp && a.segment == b.segment &&
           a.address_width_bits == b.address_width_bits;
}

bool same_operand(const Operand& a, const Operand& b) {
    return a.kind == b.kind && a.visibility == b.visibility &&
           a.reg == b.reg && a.width_bits == b.width_bits &&
           a.imm == b.imm && a.imm_width_bits == b.imm_width_bits &&
           a.imm_signed == b.imm_signed &&
           a.imm_relative == b.imm_relative &&
           a.pointer.segment == b.pointer.segment &&
           a.pointer.offset == b.pointer.offset &&
           same_mem_operand(a.mem, b.mem);
}

// P1 alignment compares every semantic decoded field (operands, widths,
// prefixes, encoding, condition/branch/flow). Mnemonic (diagnostic only) and
// raw bytes are deliberately not compared; P1 never reads .raw.
bool same_decoded_form(const DecodedInsn& lhs, const DecodedInsn& rhs) {
    if (!(lhs.ea == rhs.ea) || lhs.length != rhs.length ||
        lhs.op != rhs.op || lhs.operand_count != rhs.operand_count ||
        lhs.operand_width_bits != rhs.operand_width_bits ||
        lhs.address_width_bits != rhs.address_width_bits ||
        lhs.stack_width_bits != rhs.stack_width_bits ||
        lhs.legacy_prefix_count != rhs.legacy_prefix_count ||
        lhs.rep != rhs.rep || lhs.lock != rhs.lock ||
        lhs.seg_override != rhs.seg_override ||
        lhs.operand_size_override != rhs.operand_size_override ||
        lhs.address_size_override != rhs.address_size_override ||
        lhs.has_other_prefix != rhs.has_other_prefix ||
        lhs.encoding != rhs.encoding || lhs.cond != rhs.cond ||
        lhs.branch != rhs.branch || lhs.branch_target != rhs.branch_target ||
        lhs.flow != rhs.flow) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.operands.size(); ++i) {
        if (!same_operand(lhs.operands[i], rhs.operands[i])) {
            return false;
        }
    }
    return true;
}

bool same_flags_facts(const FlagsFacts& a, const FlagsFacts& b) {
    return a.read == b.read && a.written == b.written &&
           a.undefined == b.undefined;
}

bool same_insn_facts(const InsnFacts& facts, const InsnEffects& effects) {
    return facts.role == effects.role && facts.structure == effects.structure &&
           same_flags_facts(facts.flags, effects.flags);
}

bool same_validated_mem(const std::optional<ValidatedMemAccess>& a,
                        const std::optional<ValidatedMemAccess>& b) {
    if (a.has_value() != b.has_value()) {
        return false;
    }
    if (!a.has_value()) {
        return true;
    }
    return a->kind == b->kind && a->width_bits == b->width_bits &&
           a->has_base == b->has_base && a->base == b->base &&
           a->has_index == b->has_index && a->index == b->index &&
           a->scale == b->scale && a->disp == b->disp &&
           a->write == b->write && a->read == b->read &&
           a->segment == b->segment &&
           a->is_lea_address == b->is_lea_address &&
           a->is_call_target == b->is_call_target;
}

bool same_insn_effects(const InsnEffects& a, const InsnEffects& b) {
    if (a.role != b.role || a.structure != b.structure ||
        !same_flags_facts(a.flags, b.flags)) {
        return false;
    }
    if (a.regs.size() != b.regs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.regs.size(); ++i) {
        const ValidatedRegEffect& x = a.regs[i];
        const ValidatedRegEffect& y = b.regs[i];
        if (x.gpr != y.gpr || x.width_bits != y.width_bits ||
            x.byte_offset != y.byte_offset || x.read != y.read ||
            x.write != y.write) {
            return false;
        }
    }
    if (!same_validated_mem(a.mem, b.mem) ||
        !same_validated_mem(a.call_target_mem, b.call_target_mem)) {
        return false;
    }
    return a.is_push == b.is_push && a.push_imm == b.push_imm &&
           a.push_reg == b.push_reg && a.push_ebp == b.push_ebp &&
           a.push_imm_value == b.push_imm_value &&
           a.push_reg_index == b.push_reg_index && a.is_pop == b.is_pop &&
           a.pop_reg_index == b.pop_reg_index && a.is_call == b.is_call &&
           a.call_kind == b.call_kind &&
           a.call_target_ea == b.call_target_ea &&
           a.call_target_reg == b.call_target_reg && a.is_lea == b.is_lea &&
           a.lea_dst == b.lea_dst && a.is_fs0 == b.is_fs0 &&
           a.fs0_read == b.fs0_read && a.fs0_write == b.fs0_write &&
           a.fs0_reg == b.fs0_reg &&
           a.is_mov_ebp_esp == b.is_mov_ebp_esp &&
           a.is_mov_esp_ebp == b.is_mov_esp_ebp &&
           a.is_sub_esp_imm == b.is_sub_esp_imm &&
           a.is_add_esp_imm == b.is_add_esp_imm &&
           a.is_mov_mem_ebp_esp == b.is_mov_mem_ebp_esp &&
           a.is_xor_ebp == b.is_xor_ebp &&
           a.xor_ebp_reg == b.xor_ebp_reg &&
           a.is_mov_reg_esp == b.is_mov_reg_esp &&
           a.is_16bit_test == b.is_16bit_test &&
           a.is_hotpatch_nop == b.is_hotpatch_nop;
}

}  // namespace

P1ExtractionResult extract_actions_m1a(const FunctionAnalysis& analysis) {
    const guest_ea function_ea = analysis.function_ea;
    if (function_ea == 0) {
        return failure_result(function_ea, "p1.input_invariant", "p1_input",
                              "function_ea must be non-zero");
    }
    if (analysis.normal_ranges.empty()) {
        return failure_result(function_ea, "p1.input_invariant", "p1_input",
                              "successful FunctionAnalysis must have a "
                              "non-empty normal_ranges window");
    }
    if (analysis.cfg.blocks.empty() || analysis.cfg.insns.empty()) {
        return failure_result(function_ea, "p1.input_invariant", "p1_input",
                              "CFG blocks/instructions must be non-empty");
    }
    if (analysis.cfg.insns.size() != analysis.insns.size()) {
        return failure_result(function_ea, "p1.input_invariant", "p1_input",
                              "cfg.insns and validated insns differ in size");
    }
    for (std::size_t i = 0; i < analysis.insns.size(); ++i) {
        const CfgInsn& cfg_insn = analysis.cfg.insns[i];
        const ValidatedInsn& validated = analysis.insns[i];
        if (!same_decoded_form(cfg_insn.insn, validated.insn)) {
            return failure_result(
                function_ea, "p1.input_invariant", "p1_input",
                "cfg.insns and validated insns disagree at index " +
                    std::to_string(i) + " (decoded form)",
                validated.insn.ea);
        }
        if (!same_insn_facts(cfg_insn.facts, validated)) {
            return failure_result(
                function_ea, "p1.input_invariant", "p1_input",
                "cfg.insns and validated insns disagree at index " +
                    std::to_string(i) + " (facts role/structure/flags)",
                validated.insn.ea);
        }
        if (!cfg_insn.effects.has_value()) {
            return failure_result(
                function_ea, "p1.input_invariant", "p1_input",
                "cfg.insns effects are missing at index " +
                    std::to_string(i),
                validated.insn.ea);
        }
        if (!same_insn_effects(*cfg_insn.effects, validated)) {
            return failure_result(
                function_ea, "p1.input_invariant", "p1_input",
                "cfg.insns and validated insns disagree at index " +
                    std::to_string(i) + " (effects)",
                validated.insn.ea);
        }
    }
    if (analysis.cfg.entry_block >= analysis.cfg.blocks.size()) {
        return failure_result(function_ea, "p1.input_invariant", "p1_input",
                              "cfg entry block is out of range");
    }

    std::map<guest_ea, BlockId> block_by_begin;
    for (std::size_t b = 0; b < analysis.cfg.blocks.size(); ++b) {
        const CfgBlock& block = analysis.cfg.blocks[b];
        if (!block_by_begin.emplace(block.begin, BlockId{static_cast<u32>(b)})
                 .second) {
            return failure_result(function_ea, "p1.input_invariant", "p1_input",
                                  "duplicate CFG block begin EA");
        }
        for (const std::size_t index : block.insn_indices) {
            if (index >= analysis.cfg.insns.size()) {
                return failure_result(function_ea, "p1.input_invariant",
                                      "p1_input",
                                      "CFG block instruction index is out of "
                                      "range");
            }
        }
        for (std::size_t j = 1; j < block.insn_indices.size(); ++j) {
            if (analysis.cfg.insns[block.insn_indices[j - 1]].insn.ea >=
                analysis.cfg.insns[block.insn_indices[j]].insn.ea) {
                return failure_result(function_ea, "p1.input_invariant",
                                      "p1_input",
                                      "CFG block instruction indices are not "
                                      "in ascending EA order");
            }
        }
        for (const std::size_t successor : block.successors) {
            if (successor >= analysis.cfg.blocks.size()) {
                return failure_result(function_ea, "p1.input_invariant",
                                      "p1_input",
                                      "CFG successor index is out of range");
            }
        }
    }
    std::vector<u8> seen(analysis.insns.size(), 0);
    for (const CfgBlock& block : analysis.cfg.blocks) {
        for (const std::size_t index : block.insn_indices) {
            if (seen[index] != 0) {
                return failure_result(function_ea, "p1.input_invariant",
                                      "p1_input",
                                      "instruction appears in more than one "
                                      "CFG block");
            }
            seen[index] = 1;
        }
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (seen[i] == 0) {
            return failure_result(function_ea, "p1.input_invariant", "p1_input",
                                  "instruction is not attached to any CFG "
                                  "block");
        }
    }

    std::map<guest_ea, const CallSiteFact*> call_by_ea;
    std::map<guest_ea, u32> push_stack_off;
    for (const CallSiteFact& site : analysis.facts.call_sites) {
        if (!call_by_ea.emplace(site.ea, &site).second) {
            return failure_result(function_ea, "p1.input_invariant", "p1_input",
                                  "duplicate CallSiteFact for one EA",
                                  site.ea);
        }
        for (const CallArgFact& arg : site.args) {
            if (!push_stack_off.emplace(arg.source_ea, arg.stack_off).second) {
                return failure_result(function_ea, "p1.input_invariant",
                                      "p1_input",
                                      "one push EA is claimed by more than one "
                                      "call argument",
                                      arg.source_ea);
            }
        }
    }

    ExtractionContext ctx;
    ctx.block_by_begin = &block_by_begin;
    ctx.push_stack_off = &push_stack_off;
    ctx.call_by_ea = &call_by_ea;

    action::ActionProgram program;
    program.version = action::ActionIrVersion::M1a;
    program.revision = 0;
    program.function_ea = function_ea;
    program.entry = BlockId{static_cast<u32>(analysis.cfg.entry_block)};
    program.blocks.resize(analysis.cfg.blocks.size());
    for (std::size_t b = 0; b < analysis.cfg.blocks.size(); ++b) {
        const CfgBlock& block = analysis.cfg.blocks[b];
        ActionBlock& action_block = program.blocks[b];
        action_block.label_ea = block.begin;
        for (const std::size_t successor : block.successors) {
            action_block.successors.push_back(
                BlockId{static_cast<u32>(successor)});
        }
    }

    std::map<guest_ea, NodeId> node_by_ea;
    u32 next_node_id = 1;
    for (std::size_t b = 0; b < analysis.cfg.blocks.size(); ++b) {
        for (const std::size_t index :
             analysis.cfg.blocks[b].insn_indices) {
            const guest_ea ea = analysis.insns[index].insn.ea;
            if (!node_by_ea.emplace(ea, NodeId{next_node_id}).second) {
                return failure_result(function_ea, "p1.input_invariant",
                                      "p1_input",
                                      "duplicate instruction EA in function",
                                      ea);
            }
            program.blocks[b].nodes.push_back(NodeId{next_node_id});
            ++next_node_id;
        }
    }

    std::vector<RuleHit> rule_hits;
    rule_hits.reserve(analysis.insns.size());
    std::map<u32, std::size_t> node_index;
    program.nodes.reserve(analysis.insns.size());

    for (std::size_t b = 0; b < analysis.cfg.blocks.size(); ++b) {
        for (const std::size_t index :
             analysis.cfg.blocks[b].insn_indices) {
            const ValidatedInsn& validated = analysis.insns[index];
            const guest_ea ea = validated.insn.ea;
            const NodeId node_id = node_by_ea[ea];
            NodeBuildOutcome built = build_node(ctx, validated, node_id);
            if (!built.ok) {
                return failure_result(function_ea, built.error_code.c_str(),
                                      "p1_extract", built.error_reason, ea);
            }
            node_index.emplace(node_id.value, program.nodes.size());
            program.nodes.push_back(std::move(built.node));

            RuleHit hit;
            hit.rule = built.rule;
            hit.outcome = RuleOutcome::Matched;
            hit.reason_code = built.reason_code;
            rule_hits.push_back(std::move(hit));
        }
    }

    // CallSite links use the F1 call facts; a missing/wrong-kind node is an
    // internal invariant failure (never guessed or skipped).
    for (ActionNode& node : program.nodes) {
        if (node.kind != ActionKind::CallSite) {
            continue;
        }
        auto& payload = std::get<CallSitePayload>(node.payload);
        const auto fact_it = call_by_ea.find(payload.fact.call_ea);
        if (fact_it == call_by_ea.end()) {
            return failure_result(function_ea, "p1.call_fact_missing",
                                  "p1_extract",
                                  "CallSite fact disappeared during linking",
                                  node.sources.front().ea);
        }
        const CallSiteFact& fact = *fact_it->second;
        payload.arg_nodes.clear();
        for (const CallArgFact& arg : fact.args) {
            const auto node_it = node_by_ea.find(arg.source_ea);
            if (node_it == node_by_ea.end()) {
                return failure_result(function_ea, "p1.callsite_arg_missing",
                                      "p1_extract",
                                      "call argument source instruction is "
                                      "missing",
                                      arg.source_ea);
            }
            const auto index_it = node_index.find(node_it->second.value);
            if (index_it == node_index.end() ||
                program.nodes[index_it->second].kind != ActionKind::CallArgPush) {
                return failure_result(function_ea, "p1.callsite_arg_kind",
                                      "p1_extract",
                                      "call argument source is not CallArgPush",
                                      arg.source_ea);
            }
            payload.arg_nodes.push_back(node_it->second);
        }
        if (fact.has_cleanup) {
            const auto node_it = node_by_ea.find(fact.cleanup_ea);
            if (node_it == node_by_ea.end()) {
                return failure_result(function_ea, "p1.callsite_cleanup_missing",
                                      "p1_extract",
                                      "call cleanup instruction is missing",
                                      fact.cleanup_ea);
            }
            const auto index_it = node_index.find(node_it->second.value);
            if (index_it == node_index.end() ||
                program.nodes[index_it->second].kind != ActionKind::CallCleanup) {
                return failure_result(function_ea, "p1.callsite_cleanup_kind",
                                      "p1_extract",
                                      "call cleanup source is not CallCleanup",
                                      fact.cleanup_ea);
            }
            payload.cleanup_node = node_it->second;
        } else {
            payload.cleanup_node = std::nullopt;
        }
    }

    action::ActionProgramValidation validation;
    if (!action::validate_action_program(program, &validation)) {
        return failure_result(function_ea, "p1.program_invalid", "p1_extract",
                              validation.code + ": " + validation.reason);
    }

    P1ExtractionResult result;
    result.ok = true;
    result.changed = true;
    result.program = std::move(program);
    result.rule_hits = std::move(rule_hits);
    return result;
}

PassManifest p1_machine_to_action_manifest() {
    PassManifest manifest;
    manifest.id = kPassP1MachineToAction;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Transform;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.rule_order.assign(std::begin(kRuleOrder), std::end(kRuleOrder));
    manifest.reads_ir = {IrKind::Machine};
    manifest.writes_ir = {IrKind::Action};
    manifest.reads_analysis.clear();
    manifest.produces_analysis.clear();
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P1MachineToActionPass::manifest() const {
    return p1_machine_to_action_manifest();
}

PassResult P1MachineToActionPass::run(const PassView& view) {
    PassResult result;
    const FunctionAnalysis* machine = view.machine();
    if (machine == nullptr) {
        result.ok = false;
        result.changed = false;
        PassDiagnostic diagnostic;
        diagnostic.code = "p1.machine_missing";
        diagnostic.form = "p1_input";
        diagnostic.reason = "P1 requires a declared Machine snapshot";
        diagnostic.pass = std::string(kPassP1MachineToAction);
        result.diagnostics.push_back(std::move(diagnostic));
        return result;
    }
    P1ExtractionResult extracted = extract_actions_m1a(*machine);
    if (!extracted.ok) {
        result.ok = false;
        result.changed = false;
        result.diagnostics = std::move(extracted.diagnostics);
        return result;
    }
    result.ok = true;
    result.changed = true;
    result.next_action = std::move(extracted.program);
    result.rule_hits = std::move(extracted.rule_hits);
    result.diagnostics = std::move(extracted.diagnostics);
    return result;
}

}  // namespace age::engine::codegen
