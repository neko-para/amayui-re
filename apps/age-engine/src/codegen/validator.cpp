// Shared whole-function constraints over a built CFG / AbiFacts.
#include "codegen/validator.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/emit_util.h"

namespace age::engine::codegen {
namespace {

bool reg_sets_equal(const abi::RegSet& a, const abi::RegSet& b) {
    return a == b;
}

}  // namespace

std::vector<NormalReturn> collect_normal_returns(const Cfg& cfg) {
    std::vector<NormalReturn> returns;
    for (const CfgInsn& entry : cfg.insns) {
        if (entry.facts.structure != StructuralKind::Ret &&
            entry.facts.structure != StructuralKind::RetImm) {
            continue;
        }
        NormalReturn normal_return;
        normal_return.ea = entry.insn.ea;
        normal_return.ret_imm_bytes =
            entry.facts.structure == StructuralKind::RetImm
                ? static_cast<u16>(entry.insn.operands[0].imm & 0xFFFFu)
                : 0;
        normal_return.tail_jump = false;
        returns.push_back(normal_return);
    }
    return returns;
}

bool validate_whole_function(const AbiFacts& facts, const abi::GuestAbi* abi,
                             const WholeFunctionConstraints& constraints,
                             WholeFunctionViolation* violation) {
    WholeFunctionViolation result;
    auto finish = [&](WholeFunctionViolationKind kind) {
        result.kind = kind;
        if (violation != nullptr) {
            *violation = result;
        }
        return false;
    };

    if (constraints.entry_live_in.has_value() &&
        !reg_sets_equal(facts.entry_live_in, *constraints.entry_live_in)) {
        result.actual = facts.entry_live_in;
        result.expected = *constraints.entry_live_in;
        return finish(WholeFunctionViolationKind::kEntryLiveIn);
    }
    if (constraints.require_no_flags_read && facts.flags_read != 0) {
        result.flags_read = facts.flags_read;
        return finish(WholeFunctionViolationKind::kFlagsRead);
    }
    if (constraints.require_exit_writes_equal_abi && abi != nullptr &&
        !reg_sets_equal(facts.exit_writes, abi->writes)) {
        result.actual = facts.exit_writes;
        result.expected = abi->writes;
        return finish(WholeFunctionViolationKind::kExitWrites);
    }
    if (constraints.require_exit_writes_contain_eax &&
        !facts.exit_writes.contains(abi::Reg::EAX)) {
        result.actual = facts.exit_writes;
        result.expected = abi::RegSet::of(abi::Reg::EAX);
        return finish(WholeFunctionViolationKind::kExitWritesRequireEax);
    }
    if (constraints.require_stack_arg_reads_map_to_abi_params && abi != nullptr) {
        auto param_for_disp = [&](u32 disp) -> bool {
            if (disp < 8 || ((disp - 8) % 4) != 0) {
                return false;
            }
            const u32 off = disp - 8;
            for (const abi::GuestParam& p : abi->params) {
                if (p.loc.kind == abi::Location::Kind::Stack &&
                    p.loc.stack_off == off) {
                    return true;
                }
            }
            return false;
        };
        for (const StackArgRead& read : facts.stack_arg_reads) {
            if (!read.ebp_relative || read.width_bits != 32 ||
                !param_for_disp(read.ebp_disp)) {
                result.stack_arg_disp = read.ebp_disp;
                result.stack_arg_width_bits = read.width_bits;
                return finish(WholeFunctionViolationKind::kStackArgUnmapped);
            }
        }
    }
    if (constraints.require_no_stack_arg_reads &&
        !facts.stack_arg_reads.empty()) {
        return finish(WholeFunctionViolationKind::kStackArgReadsPresent);
    }
    if (constraints.require_no_memory_reads && !facts.memory_reads.empty()) {
        return finish(WholeFunctionViolationKind::kMemoryReadsPresent);
    }
    if (constraints.require_no_memory_writes && !facts.memory_writes.empty()) {
        return finish(WholeFunctionViolationKind::kMemoryWritesPresent);
    }
    if (constraints.normal_return_count.has_value() &&
        facts.normal_returns.size() != *constraints.normal_return_count) {
        result.normal_return_count = facts.normal_returns.size();
        return finish(WholeFunctionViolationKind::kNormalReturnCount);
    }
    if (constraints.require_plain_returns) {
        for (const NormalReturn& normal_return : facts.normal_returns) {
            if (normal_return.ret_imm_bytes != 0) {
                result.ret_ea = normal_return.ea;
                return finish(WholeFunctionViolationKind::kRetImm);
            }
        }
    }
    if (violation != nullptr) {
        *violation = result;
    }
    return true;
}

bool validate_abi_shape(const abi::FunctionEntry& entry,
                        const AbiShapeConstraints& constraints,
                        AbiShapeViolation* violation) {
    const abi::GuestAbi& abi = entry.abi;
    AbiShapeViolation result;
    auto finish = [&](AbiShapeViolationKind kind) {
        result.kind = kind;
        if (violation != nullptr) {
            *violation = result;
        }
        return false;
    };
    auto fill_actual = [&]() {
        result.arg_area_mode = abi.arg_area_mode;
        result.ret_kind = abi.ret.kind;
        result.ret_value_cls = abi.ret.value_cls;
        result.ret_regs = abi.ret.regs;
        result.ret_width_bits = abi.ret.width_bits;
    };

    if (entry.abi_id == abi::kUnknownAbi) {
        return finish(AbiShapeViolationKind::kUnknownAbiId);
    }
    if (abi.id != entry.abi_id) {
        return finish(AbiShapeViolationKind::kAbiIdMismatch);
    }
    if (constraints.require_direct_arg_area &&
        abi.arg_area_mode != abi::ArgAreaMode::Direct) {
        fill_actual();
        return finish(AbiShapeViolationKind::kArgAreaMode);
    }
    if (constraints.check_this) {
        const bool this_loc_none =
            constraints.allow_this_loc_none &&
            abi.this_loc.kind == abi::Location::Kind::None;
        const bool this_loc_allowed =
            constraints.allowed_this_loc.has_value() &&
            abi.this_loc == *constraints.allowed_this_loc;
        if (abi.this_unused != constraints.this_unused ||
            !(this_loc_none || this_loc_allowed)) {
            return finish(AbiShapeViolationKind::kThis);
        }
    }
    if (constraints.min_params_count.has_value() ||
        constraints.max_params_count.has_value()) {
        const std::size_t min_count =
            constraints.min_params_count.value_or(0);
        const std::size_t max_count = constraints.max_params_count.value_or(
            constraints.params.size());
        if (static_cast<std::size_t>(abi.params_count) !=
                abi.params.size() ||
            abi.params.size() < min_count ||
            abi.params.size() > max_count ||
            abi.params.size() > constraints.params.size()) {
            return finish(AbiShapeViolationKind::kParamCount);
        }
    } else if (static_cast<std::size_t>(abi.params_count) !=
                   constraints.params_count ||
               abi.params.size() != constraints.params.size()) {
        return finish(AbiShapeViolationKind::kParamCount);
    }
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const abi::GuestParam& p = abi.params[i];
        const GuestParamShape& expected = constraints.params[i];
        if (p.index != static_cast<u16>(i) || p.cls != expected.cls ||
            p.size != expected.size || p.is_this != expected.is_this ||
            !(p.loc == expected.loc)) {
            result.param_index = i;
            return finish(AbiShapeViolationKind::kParam);
        }
    }
    if (constraints.check_ret) {
        if (abi.ret.kind != constraints.ret_kind) {
            fill_actual();
            return finish(AbiShapeViolationKind::kRetKind);
        }
        if (abi.ret.value_cls != constraints.ret_value_cls) {
            fill_actual();
            return finish(AbiShapeViolationKind::kRetValueClass);
        }
        if (!reg_sets_equal(abi.ret.regs, constraints.ret_regs)) {
            fill_actual();
            return finish(AbiShapeViolationKind::kRetRegs);
        }
        if (abi.ret.width_bits != constraints.ret_width_bits) {
            fill_actual();
            return finish(AbiShapeViolationKind::kRetWidth);
        }
    }
    if (constraints.check_cleanup) {
        if (constraints.combined_cleanup_check) {
            if (abi.cleanup.owner != constraints.cleanup_owner ||
                abi.cleanup.ret_imm_bytes !=
                    constraints.cleanup_ret_imm_bytes ||
                abi.cleanup.unique_ret != constraints.cleanup_unique_ret ||
                abi.cleanup.normal_ret_count !=
                    constraints.cleanup_normal_ret_count) {
                return finish(AbiShapeViolationKind::kCleanupCombined);
            }
        } else {
            if (abi.cleanup.owner != constraints.cleanup_owner ||
                abi.cleanup.ret_imm_bytes !=
                    constraints.cleanup_ret_imm_bytes) {
                return finish(AbiShapeViolationKind::kCleanupOwnerOrRetImm);
            }
            if (constraints.check_cleanup_unique_or_count &&
                (abi.cleanup.unique_ret != constraints.cleanup_unique_ret ||
                 abi.cleanup.normal_ret_count !=
                     constraints.cleanup_normal_ret_count)) {
                return finish(AbiShapeViolationKind::kCleanupUniqueOrCount);
            }
        }
    }
    if (violation != nullptr) {
        *violation = result;
    }
    return true;
}

// ---------------------------------------------------------------------------
// P5 shared function semantics.
// ---------------------------------------------------------------------------

namespace {

constexpr FlagsMask kSharedTrackedFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

std::string shared_format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

Diagnostic shared_diagnostic(const DecodedInsn& insn, const char* code,
                             std::string reason, std::string module,
                             std::optional<guest_ea> fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.module = std::move(module);
    diagnostic.fn_ea = fn_ea.value_or(0);
    diagnostic.insn_ea = insn.ea;
    if (!insn.mnemonic.empty()) {
        diagnostic.mnemonic = insn.mnemonic;
    }
    diagnostic.form = insn.mnemonic.empty() ? std::string("form")
                                            : insn.mnemonic;
    diagnostic.reason =
        "[" + shared_format_ea(insn.ea) + "] " + std::move(reason);
    return diagnostic;
}

bool shared_fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

Diagnostic shared_function_diagnostic(const char* code, std::string form,
                                      std::string reason, guest_ea fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.form = std::move(form);
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

bool shared_has_prefix(const DecodedInsn& insn) {
    return insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
           insn.seg_override != SegOverride::None ||
           insn.operand_size_override || insn.address_size_override ||
           insn.has_other_prefix;
}

bool shared_is_esp(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 &&
           reg.index == static_cast<u8>(Gpr32::Esp);
}

bool shared_is_ebp(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 &&
           reg.index == static_cast<u8>(Gpr32::Ebp);
}

bool shared_is_gpr32(const Operand& op, u8* index = nullptr) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.reg.index >= 8 || op.width_bits != 32) {
        return false;
    }
    if (index != nullptr) {
        *index = op.reg.index;
    }
    return true;
}

bool shared_is_nonframe_gpr32(const Operand& op, u8* index = nullptr) {
    if (!shared_is_gpr32(op, index)) {
        return false;
    }
    return !shared_is_esp(op.reg) && !shared_is_ebp(op.reg);
}

bool shared_is_gpr8(const Operand& op, u8* parent = nullptr,
                    u8* byte_offset = nullptr) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr8 ||
        op.reg.index >= 8 || op.width_bits != 8) {
        return false;
    }
    const u8 index = op.reg.index;
    if (index < 4) {
        if (parent != nullptr) {
            *parent = index;
        }
        if (byte_offset != nullptr) {
            *byte_offset = 0;
        }
    } else {
        if (parent != nullptr) {
            *parent = static_cast<u8>(index - 4);
        }
        if (byte_offset != nullptr) {
            *byte_offset = 1;
        }
    }
    return true;
}

bool shared_is_callee_saved_index(u8 index) {
    return index == static_cast<u8>(Gpr32::Ebx) ||
           index == static_cast<u8>(Gpr32::Esi) ||
           index == static_cast<u8>(Gpr32::Edi);
}

std::optional<abi::Reg> shared_abi_reg_for_gpr32(u8 index) {
    switch (index) {
        case static_cast<u8>(Gpr32::Eax): return abi::Reg::EAX;
        case static_cast<u8>(Gpr32::Ecx): return abi::Reg::ECX;
        case static_cast<u8>(Gpr32::Edx): return abi::Reg::EDX;
        case static_cast<u8>(Gpr32::Ebx): return abi::Reg::EBX;
        case static_cast<u8>(Gpr32::Esi): return abi::Reg::ESI;
        case static_cast<u8>(Gpr32::Edi): return abi::Reg::EDI;
        default: return std::nullopt;
    }
}

bool shared_direct_branch_form(const DecodedInsn& insn) {
    if (insn.operand_count != 1 || insn.branch != BranchKind::Direct ||
        !insn.branch_target.has_value() ||
        insn.operands[0].kind != OperandKind::Imm ||
        !insn.operands[0].imm_relative ||
        insn.operands[0].width_bits != 32 ||
        !(insn.operands[0].imm_width_bits == 8 ||
          insn.operands[0].imm_width_bits == 32)) {
        return false;
    }
    return true;
}

FlagsMask shared_condition_reads(Cond cond, bool* supported) {
    if (supported != nullptr) {
        *supported = true;
    }
    switch (cond) {
        case Cond::O:
        case Cond::No:
            return kFlagOf;
        case Cond::B:
        case Cond::Ae:
            return kFlagCf;
        case Cond::E:
        case Cond::Ne:
            return kFlagZf;
        case Cond::Be:
        case Cond::A:
            return kFlagCf | kFlagZf;
        case Cond::S:
        case Cond::Ns:
            return kFlagSf;
        case Cond::L:
        case Cond::Ge:
            return kFlagSf | kFlagOf;
        case Cond::Le:
        case Cond::G:
            return kFlagZf | kFlagSf | kFlagOf;
        default:
            if (supported != nullptr) {
                *supported = false;
            }
            return 0;
    }
}

bool shared_classify_memory(const Operand& op, ValidatedMemAccess* out,
                            std::string* reason) {
    if (op.kind != OperandKind::Mem) {
        *reason = "expected a memory operand";
        return false;
    }
    const MemOperand& mem = op.mem;
    if (mem.address_width_bits != 32) {
        *reason = "memory address width must be 32 bits";
        return false;
    }
    if (op.width_bits != 8 && op.width_bits != 32) {
        *reason = "only 8-bit and 32-bit memory operands are in the shared table";
        return false;
    }
    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
        mem.base.index >= 8) {
        *reason = "memory operand needs a 32-bit base GPR";
        return false;
    }
    const std::int64_t raw_disp = mem.has_disp ? mem.disp : 0;
    if (raw_disp < static_cast<std::int64_t>(
                       std::numeric_limits<std::int32_t>::min()) ||
        raw_disp > static_cast<std::int64_t>(
                       std::numeric_limits<std::int32_t>::max())) {
        *reason = "memory displacement is outside the signed 32-bit range";
        return false;
    }
    if (mem.has_index) {
        if (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8) {
            *reason = "memory index must be a 32-bit GPR";
            return false;
        }
        if (mem.index.index == static_cast<u8>(Gpr32::Esp) ||
            mem.index.index == static_cast<u8>(Gpr32::Ebp)) {
            *reason = "ESP/EBP cannot be a memory index";
            return false;
        }
        if (mem.scale != 1 && mem.scale != 2 && mem.scale != 4 &&
            mem.scale != 8) {
            *reason = "memory index scale must be 1/2/4/8";
            return false;
        }
    }

    ValidatedMemAccess access;
    access.width_bits = op.width_bits;
    access.has_base = true;
    access.base = static_cast<Gpr32>(mem.base.index);
    access.disp = static_cast<std::int32_t>(raw_disp);

    if (mem.base.index == static_cast<u8>(Gpr32::Esp)) {
        *reason = "ESP-relative memory is a guest stack form outside the "
                  "shared body table (no 05 FramePlan)";
        return false;
    }
    if (mem.base.index == static_cast<u8>(Gpr32::Ebp)) {
        if (mem.has_index) {
            *reason = "EBP-relative memory with an index is not a local or "
                      "stack-argument form";
            return false;
        }
        if (access.disp < 0) {
            access.kind = ValidatedMemKind::StackLocal;
            *out = access;
            return true;
        }
        if (access.disp >= 8) {
            if (access.width_bits != 32) {
                *reason = "stack-argument reads must be 32-bit";
                return false;
            }
            if (((access.disp - 8) % 4) != 0) {
                *reason = "stack-argument displacement must be 4-byte aligned";
                return false;
            }
            access.kind = ValidatedMemKind::StackArg;
            *out = access;
            return true;
        }
        *reason = "EBP-relative memory must be a local (disp < 0) or stack "
                  "argument (disp >= 8)";
        return false;
    }

    access.kind = ValidatedMemKind::General;
    access.has_index = mem.has_index;
    if (mem.has_index) {
        access.index = static_cast<Gpr32>(mem.index.index);
        access.scale = mem.scale;
    }
    *out = access;
    return true;
}

void shared_add_effect(ValidatedInsn& result, Gpr32 gpr, u8 width_bits,
                       u8 byte_offset, bool read, bool write) {
    ValidatedRegEffect effect;
    effect.gpr = gpr;
    effect.width_bits = width_bits;
    effect.byte_offset = byte_offset;
    effect.read = read;
    effect.write = write;
    result.regs.push_back(effect);
}

bool shared_add_operand_effect(ValidatedInsn& result, const Operand& op,
                               bool read, bool write) {
    if (op.kind != OperandKind::Reg) {
        return false;
    }
    if (op.reg.cls == RegClass::Gpr32 && op.reg.index < 8 &&
        op.width_bits == 32) {
        shared_add_effect(result, static_cast<Gpr32>(op.reg.index), 32, 0, read,
                          write);
        return true;
    }
    u8 parent = 0;
    u8 byte_offset = 0;
    if (shared_is_gpr8(op, &parent, &byte_offset)) {
        shared_add_effect(result, static_cast<Gpr32>(parent), 8, byte_offset,
                          read, write);
        return true;
    }
    return false;
}

void shared_add_memory_effects(ValidatedInsn& result,
                               const ValidatedMemAccess& access) {
    if (access.kind != ValidatedMemKind::General) {
        return;
    }
    if (access.has_base) {
        shared_add_effect(result, access.base, 32, 0, true, false);
    }
    if (access.has_index) {
        shared_add_effect(result, access.index, 32, 0, true, false);
    }
}

bool shared_immediate_matches(const Operand& src, u8 width_bits) {
    if (src.kind != OperandKind::Imm || src.imm_relative ||
        src.width_bits != width_bits) {
        return false;
    }
    if (width_bits == 32) {
        return src.imm_width_bits == 8 || src.imm_width_bits == 32;
    }
    return src.imm_width_bits == width_bits;
}

bool shared_constant_result_binary(const DecodedInsn& insn,
                                   const Operand& src) {
    if (src.kind != OperandKind::Imm || src.width_bits != 32 ||
        src.imm_relative) {
        return false;
    }
    const u32 value = static_cast<u32>(src.imm);
    if (insn.op == Op::Or) {
        return value == 0xFFFFFFFFu;
    }
    if (insn.op == Op::And) {
        return value == 0u;
    }
    return false;
}

u8 shared_local_mask(u8 width_bits) {
    if (width_bits == 8) {
        return 0x01u;
    }
    if (width_bits == 16) {
        return 0x03u;
    }
    return 0x0Fu;
}

u8 shared_reg_mask(u8 width_bits, u8 byte_offset) {
    const u8 mask = shared_local_mask(width_bits);
    return static_cast<u8>((mask << byte_offset) & 0x0Fu);
}

ClassifyResult classify_shared_instruction(const DecodedInsn& insn,
                                           std::string module,
                                           std::optional<guest_ea> fn_ea) {
    ValidatedInsn validated;
    Diagnostic diagnostic;
    ClassifyResult result;
    if (!validate_instruction(insn, &validated, &diagnostic, std::move(module),
                              fn_ea)) {
        result.diagnostic = std::move(diagnostic);
        return result;
    }
    result.facts = InsnFacts{validated.role, validated.structure,
                             validated.flags};
    return result;
}

}  // namespace

bool validate_instruction(const DecodedInsn& insn, ValidatedInsn* out,
                          Diagnostic* diagnostic, std::string module,
                          std::optional<guest_ea> fn_ea) {
    auto fail = [&](const char* code, std::string reason) {
        return shared_fail(
            diagnostic,
            shared_diagnostic(insn, code, std::move(reason),
                              std::move(module), fn_ea));
    };
    if (out == nullptr) {
        return fail(kDiagCodeFormUnsupported,
                    "validate_instruction requires a non-null output pointer");
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return fail(kDiagCodeFormUnsupported,
                    "non-legacy instruction encoding is not in the shared "
                    "body table");
    }
    if (shared_has_prefix(insn)) {
        return fail(kDiagCodeFormUnsupported,
                    "legacy prefixes are outside the shared body table");
    }
    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return fail(kDiagCodeFormUnsupported,
                    "the shared body table requires 32-bit guest address and "
                    "stack widths");
    }

    ValidatedInsn result;
    result.insn = insn;
    auto direct = [&]() {
        result.role = InsnRole::Direct;
        result.structure = StructuralKind::None;
    };
    auto structural = [&](StructuralKind kind) {
        result.role = InsnRole::Structural;
        result.structure = kind;
    };
    auto record_memory = [&](const ValidatedMemAccess& access) {
        result.mem = access;
    };
    auto read_register = [&](const Operand& op) {
        return shared_add_operand_effect(result, op, true, false);
    };
    auto write_register = [&](const Operand& op) {
        return shared_add_operand_effect(result, op, false, true);
    };

    auto handle_value_mov = [&]() -> bool {
        if (insn.operand_count != 2) {
            return fail(kDiagCodeFormUnsupported,
                        "mov value forms need exactly two operands");
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind == OperandKind::Reg && dst.width_bits == 32 &&
            shared_is_gpr32(dst)) {
            if (shared_is_esp(dst.reg) || shared_is_ebp(dst.reg)) {
                return fail(kDiagCodeFormUnsupported,
                            "ESP/EBP cannot be a value-register destination");
            }
            if (src.kind == OperandKind::Reg) {
                if (!shared_is_gpr32(src) ||
                    shared_is_esp(src.reg) || shared_is_ebp(src.reg)) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r32,r32 requires a non-frame 32-bit GPR "
                                "source");
                }
                if (!read_register(src) || !write_register(dst)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported mov r32 register operands");
                }
                return true;
            }
            if (src.kind == OperandKind::Imm) {
                if (!shared_immediate_matches(src, 32)) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r32,imm requires an 8/32-bit immediate "
                                "normalized to 32 bits");
                }
                if (!write_register(dst)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported mov r32 destination");
                }
                return true;
            }
            if (src.kind == OperandKind::Mem) {
                if (src.width_bits != 32) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r32 source memory must be 32-bit");
                }
                ValidatedMemAccess access;
                std::string reason;
                if (!shared_classify_memory(src, &access, &reason)) {
                    return fail(kDiagCodeFormUnsupported, std::move(reason));
                }
                if (access.kind == ValidatedMemKind::StackArg &&
                    access.width_bits != 32) {
                    return fail(kDiagCodeFormUnsupported,
                                "stack-argument read must be 32-bit");
                }
                record_memory(access);
                shared_add_memory_effects(result, access);
                if (!write_register(dst)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported mov r32 destination");
                }
                return true;
            }
            return fail(kDiagCodeFormUnsupported,
                        "mov r32 source is outside the shared value table");
        }

        if (dst.kind == OperandKind::Reg && dst.width_bits == 8 &&
            dst.reg.cls == RegClass::Gpr8) {
            if (src.kind == OperandKind::Reg) {
                if (src.reg.cls != RegClass::Gpr8) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r8,r8 requires an 8-bit register source");
                }
                if (src.width_bits != 8) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r8,r8 requires matching 8-bit widths");
                }
                if (!read_register(src) || !write_register(dst)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported mov r8 register operands");
                }
                return true;
            }
            if (src.kind == OperandKind::Imm) {
                if (!shared_immediate_matches(src, 8)) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r8,imm requires an 8-bit immediate");
                }
                if (!write_register(dst)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported mov r8 destination");
                }
                return true;
            }
            if (src.kind == OperandKind::Mem) {
                if (src.width_bits != 8) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov r8 source memory must be 8-bit");
                }
                ValidatedMemAccess access;
                std::string reason;
                if (!shared_classify_memory(src, &access, &reason)) {
                    return fail(kDiagCodeFormUnsupported, std::move(reason));
                }
                if (access.kind == ValidatedMemKind::StackArg) {
                    return fail(kDiagCodeFormUnsupported,
                                "8-bit stack-argument reads are not in the "
                                "shared table");
                }
                record_memory(access);
                shared_add_memory_effects(result, access);
                if (!write_register(dst)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported mov r8 destination");
                }
                return true;
            }
            return fail(kDiagCodeFormUnsupported,
                        "mov r8 source is outside the shared value table");
        }

        if (dst.kind == OperandKind::Mem) {
            ValidatedMemAccess access;
            std::string reason;
            if (!shared_classify_memory(dst, &access, &reason)) {
                return fail(kDiagCodeFormUnsupported, std::move(reason));
            }
            if (access.kind != ValidatedMemKind::StackLocal) {
                return fail(kDiagCodeFormUnsupported,
                            "only EBP-relative host-local slots are writable; "
                            "general guest memory writes are outside the "
                            "shared CFG body table");
            }
            access.write = true;
            if (access.width_bits != 32 && access.width_bits != 8) {
                return fail(kDiagCodeFormUnsupported,
                            "host-local writes are 32-bit or 8-bit");
            }
            if (src.kind == OperandKind::Reg) {
                if (access.width_bits == 32) {
                    if (!shared_is_nonframe_gpr32(src)) {
                        return fail(kDiagCodeFormUnsupported,
                                    "mov [local],r32 requires a non-frame "
                                    "32-bit GPR source");
                    }
                } else {
                    if (src.reg.cls != RegClass::Gpr8 ||
                        src.width_bits != 8) {
                        return fail(kDiagCodeFormUnsupported,
                                    "mov [local],r8 requires an 8-bit "
                                    "register source");
                    }
                }
                if (!read_register(src)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported local write source");
                }
            } else if (src.kind == OperandKind::Imm) {
                if (!shared_immediate_matches(src, access.width_bits)) {
                    return fail(kDiagCodeFormUnsupported,
                                "mov [local],imm width does not match the "
                                "local slot");
                }
            } else {
                return fail(kDiagCodeFormUnsupported,
                            "mov [local] source must be a register or "
                            "immediate");
            }
            record_memory(access);
            return true;
        }

        return fail(kDiagCodeFormUnsupported,
                    "mov destination/source is outside the shared body table");
    };

    auto handle_binary = [&]() -> bool {
        if (insn.operand_count != 2) {
            return fail(kDiagCodeFormUnsupported,
                        "binary value forms need exactly two operands");
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        const bool compare_only =
            insn.op == Op::Cmp || insn.op == Op::Test;
        const bool zeroing =
            !compare_only && detail::is_zeroing_idiom(insn, dst, src);

        u8 width = 0;
        if (dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
            dst.width_bits == 32) {
            if (shared_is_esp(dst.reg) || shared_is_ebp(dst.reg)) {
                return fail(kDiagCodeFormUnsupported,
                            "ESP/EBP cannot be a value-register destination");
            }
            width = 32;
        } else if (dst.kind == OperandKind::Reg &&
                   dst.reg.cls == RegClass::Gpr8 && dst.width_bits == 8) {
            width = 8;
        } else {
            return fail(kDiagCodeFormUnsupported,
                        "binary value destination must be a 32-bit GPR");
        }

        if (width == 8 && insn.op != Op::Cmp && insn.op != Op::Test) {
            return fail(kDiagCodeFormUnsupported,
                        "8-bit ALU forms are limited to cmp/test in the "
                        "shared body table; 8-bit mov and subregister writes "
                        "are supported through mov");
        }
        const FlagsMask written =
            kFlagCf | kFlagZf | kFlagSf | kFlagOf;
        if (zeroing) {
            if (!write_register(dst)) {
                return fail(kDiagCodeFormUnsupported,
                            "unsupported zeroing destination");
            }
            result.flags.written = written;
            return true;
        }
        const bool constant_result =
            shared_constant_result_binary(insn, src);

        if (!constant_result && !read_register(dst)) {
            return fail(kDiagCodeFormUnsupported,
                        "unsupported binary destination register");
        }
        if (src.kind == OperandKind::Reg) {
            if (width == 32) {
                if (!shared_is_gpr32(src) || shared_is_esp(src.reg) ||
                    shared_is_ebp(src.reg)) {
                    return fail(kDiagCodeFormUnsupported,
                                "binary r32 source must be a non-frame "
                                "32-bit GPR");
                }
            } else {
                if (src.reg.cls != RegClass::Gpr8 || src.width_bits != 8) {
                    return fail(kDiagCodeFormUnsupported,
                                "binary r8 source must be an 8-bit register");
                }
            }
            if (!read_register(src)) {
                return fail(kDiagCodeFormUnsupported,
                            "unsupported binary source register");
            }
        } else if (src.kind == OperandKind::Imm) {
            if (!shared_immediate_matches(src, width)) {
                return fail(kDiagCodeFormUnsupported,
                            "binary immediate width does not match the "
                            "destination");
            }
        } else if (src.kind == OperandKind::Mem) {
            if (src.width_bits != width) {
                return fail(kDiagCodeFormUnsupported,
                            "binary memory operand width does not match the "
                            "destination");
            }
            ValidatedMemAccess access;
            std::string reason;
            if (!shared_classify_memory(src, &access, &reason)) {
                return fail(kDiagCodeFormUnsupported, std::move(reason));
            }
            if (access.kind == ValidatedMemKind::StackArg &&
                access.width_bits != 32) {
                return fail(kDiagCodeFormUnsupported,
                            "stack-argument reads must be 32-bit");
            }
            record_memory(access);
            shared_add_memory_effects(result, access);
        } else {
            return fail(kDiagCodeFormUnsupported,
                        "binary source is outside the shared value table");
        }

        if (!compare_only) {
            if (!write_register(dst)) {
                return fail(kDiagCodeFormUnsupported,
                            "unsupported binary destination register");
            }
        }
        result.flags.written = written;
        return true;
    };

    auto handle_sbb = [&]() -> bool {
        if (insn.operand_count != 2) {
            return fail(kDiagCodeFormUnsupported,
                        "sbb needs exactly two operands");
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (!shared_is_nonframe_gpr32(dst)) {
            return fail(kDiagCodeFormUnsupported,
                        "sbb destination must be a non-frame 32-bit GPR");
        }
        if (!read_register(dst)) {
            return fail(kDiagCodeFormUnsupported,
                        "unsupported sbb destination");
        }
        if (src.kind == OperandKind::Reg) {
            if (!shared_is_nonframe_gpr32(src)) {
                return fail(kDiagCodeFormUnsupported,
                            "sbb r32 source must be a non-frame 32-bit GPR");
            }
            if (!read_register(src)) {
                return fail(kDiagCodeFormUnsupported,
                            "unsupported sbb source register");
            }
        } else if (src.kind == OperandKind::Imm) {
            if (!shared_immediate_matches(src, 32)) {
                return fail(kDiagCodeFormUnsupported,
                            "sbb r32,imm requires an 8/32-bit immediate");
            }
        } else if (src.kind == OperandKind::Mem) {
            if (src.width_bits != 32) {
                return fail(kDiagCodeFormUnsupported,
                            "sbb memory source must be 32-bit");
            }
            ValidatedMemAccess access;
            std::string reason;
            if (!shared_classify_memory(src, &access, &reason)) {
                return fail(kDiagCodeFormUnsupported, std::move(reason));
            }
            record_memory(access);
            shared_add_memory_effects(result, access);
        } else {
            return fail(kDiagCodeFormUnsupported,
                        "sbb source is outside the shared value table");
        }
        if (!write_register(dst)) {
            return fail(kDiagCodeFormUnsupported,
                        "unsupported sbb destination register");
        }
        result.flags.read = kFlagCf;
        result.flags.written = kFlagCf | kFlagZf | kFlagSf | kFlagOf;
        return true;
    };

    auto handle_inc = [&]() -> bool {
        if (insn.operand_count != 1 || !shared_is_nonframe_gpr32(insn.operands[0])) {
            return fail(kDiagCodeFormUnsupported,
                        "inc requires a non-frame 32-bit GPR operand");
        }
        if (!read_register(insn.operands[0]) ||
            !write_register(insn.operands[0])) {
            return fail(kDiagCodeFormUnsupported,
                        "unsupported inc destination");
        }
        result.flags.written = kFlagZf | kFlagSf | kFlagOf;
        return true;
    };

    auto handle_shift = [&]() -> bool {
        if (insn.operand_count != 2 ||
            !shared_is_nonframe_gpr32(insn.operands[0])) {
            return fail(kDiagCodeFormUnsupported,
                        "shift requires a non-frame 32-bit GPR destination and "
                        "an immediate count");
        }
        const Operand& count = insn.operands[1];
        if (count.kind != OperandKind::Imm || count.imm_relative ||
            count.imm_width_bits != 8) {
            return fail(kDiagCodeFormUnsupported,
                        "shift count must be an 8-bit immediate");
        }
        if (!read_register(insn.operands[0]) ||
            !write_register(insn.operands[0])) {
            return fail(kDiagCodeFormUnsupported,
                        "unsupported shift destination");
        }
        const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
        if (masked != 0) {
            result.flags.written = kFlagCf | kFlagZf;
            // The shared emitter only materializes CF/ZF for shifts. SF/OF
            // are therefore made undefined after a nonzero masked count so a
            // later flag consumer cannot reuse a stale value.
            result.flags.undefined = kFlagSf | kFlagOf;
        }
        return true;
    };

    switch (insn.op) {
        case Op::Nop: {
            if (insn.operand_count != 0 || insn.length != 1) {
                return fail(kDiagCodeFormUnsupported,
                            "only the single-byte nop is in the shared table");
            }
            direct();
            break;
        }
        case Op::Push: {
            if (insn.operand_count != 1) {
                return fail(kDiagCodeFormUnsupported,
                            "push requires one operand");
            }
            const Operand& source = insn.operands[0];
            if (source.kind == OperandKind::Imm) {
                if (!shared_immediate_matches(source, 32)) {
                    return fail(kDiagCodeFormUnsupported,
                                "push call-argument immediate must be a "
                                "32-bit non-relative immediate");
                }
                structural(StructuralKind::PushCallArg);
                break;
            }
            if (!shared_is_gpr32(source)) {
                return fail(kDiagCodeFormUnsupported,
                            "push requires a 32-bit GPR or 32-bit immediate "
                            "operand");
            }
            const u8 index = source.reg.index;
            if (index == static_cast<u8>(Gpr32::Ebp)) {
                structural(StructuralKind::PushEbp);
            } else if (shared_is_callee_saved_index(index)) {
                structural(StructuralKind::PushCalleeSaved);
            } else if (index == static_cast<u8>(Gpr32::Eax) ||
                       index == static_cast<u8>(Gpr32::Ecx) ||
                       index == static_cast<u8>(Gpr32::Edx)) {
                structural(StructuralKind::PushCallArg);
                if (!read_register(source)) {
                    return fail(kDiagCodeFormUnsupported,
                                "unsupported push call-argument register");
                }
            } else {
                return fail(kDiagCodeFormUnsupported,
                            "push is only supported for EBP, callee-saved "
                            "EBX/ESI/EDI, call-argument EAX/ECX/EDX and "
                            "32-bit immediates");
            }
            break;
        }
        case Op::Pop: {
            if (insn.operand_count != 1 ||
                !shared_is_gpr32(insn.operands[0])) {
                return fail(kDiagCodeFormUnsupported,
                            "pop requires a 32-bit GPR operand");
            }
            const u8 index = insn.operands[0].reg.index;
            if (index == static_cast<u8>(Gpr32::Ebp)) {
                structural(StructuralKind::PopEbp);
            } else if (shared_is_callee_saved_index(index)) {
                structural(StructuralKind::PopCalleeSaved);
            } else {
                return fail(kDiagCodeFormUnsupported,
                            "pop is only supported for EBP and callee-saved "
                            "EBX/ESI/EDI");
            }
            break;
        }
        case Op::Mov: {
            if (insn.operand_count == 2 &&
                shared_is_gpr32(insn.operands[0]) &&
                insn.operands[0].reg.index ==
                    static_cast<u8>(Gpr32::Ebp) &&
                insn.operands[1].kind == OperandKind::Reg &&
                shared_is_gpr32(insn.operands[1]) &&
                insn.operands[1].reg.index ==
                    static_cast<u8>(Gpr32::Esp)) {
                structural(StructuralKind::SetFrameBase);
                break;
            }
            if (insn.operand_count == 2 &&
                shared_is_gpr32(insn.operands[0]) &&
                insn.operands[0].reg.index ==
                    static_cast<u8>(Gpr32::Esp) &&
                insn.operands[1].kind == OperandKind::Reg &&
                shared_is_gpr32(insn.operands[1]) &&
                insn.operands[1].reg.index ==
                    static_cast<u8>(Gpr32::Ebp)) {
                structural(StructuralKind::RestoreStack);
                break;
            }
            if (!handle_value_mov()) {
                return false;
            }
            direct();
            break;
        }
        case Op::Sub: {
            if (insn.operand_count == 2 &&
                shared_is_gpr32(insn.operands[0]) &&
                insn.operands[0].reg.index ==
                    static_cast<u8>(Gpr32::Esp) &&
                shared_immediate_matches(insn.operands[1], 32)) {
                structural(StructuralKind::SubEspImm);
                // sub esp,imm writes guest arithmetic flags, but the shared
                // CFG body emits no guest ESP value/flags for this structural
                // marker. Mark the tracked flags undefined so a consumer
                // cannot reuse the previous instruction's flags across it.
                result.flags.undefined = kSharedTrackedFlags;
                break;
            }
            if (!handle_binary()) {
                return false;
            }
            direct();
            break;
        }
        case Op::Add: {
            if (insn.operand_count == 2 &&
                shared_is_gpr32(insn.operands[0]) &&
                insn.operands[0].reg.index ==
                    static_cast<u8>(Gpr32::Esp) &&
                shared_immediate_matches(insn.operands[1], 32)) {
                structural(StructuralKind::AddEspImm);
                // add esp,imm writes guest arithmetic flags, but the shared
                // CFG body emits no guest ESP value/flags for this structural
                // marker (same rule as sub esp,imm). Mark the tracked flags
                // undefined so a consumer cannot reuse prior flags across it.
                result.flags.undefined = kSharedTrackedFlags;
                break;
            }
            if (insn.operand_count == 2 &&
                shared_is_gpr32(insn.operands[0]) &&
                insn.operands[0].reg.index ==
                    static_cast<u8>(Gpr32::Esp)) {
                return fail(kDiagCodeFormUnsupported,
                            "add esp with a non-immediate source is outside "
                            "the shared call-cleanup table");
            }
            if (!handle_binary()) {
                return false;
            }
            direct();
            break;
        }
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test: {
            if (!handle_binary()) {
                return false;
            }
            direct();
            break;
        }
        case Op::Sbb: {
            if (!handle_sbb()) {
                return false;
            }
            direct();
            break;
        }
        case Op::Inc: {
            if (!handle_inc()) {
                return false;
            }
            direct();
            break;
        }
        case Op::Sar:
        case Op::Shr: {
            if (!handle_shift()) {
                return false;
            }
            direct();
            break;
        }
        case Op::Jmp: {
            if (!shared_direct_branch_form(insn)) {
                return fail(kDiagCodeFormUnsupported,
                            "only a direct in-function jmp is supported");
            }
            direct();
            break;
        }
        case Op::Jcc: {
            if (!shared_direct_branch_form(insn)) {
                return fail(kDiagCodeFormUnsupported,
                            "only a direct in-function jcc is supported");
            }
            bool supported = false;
            const FlagsMask read = shared_condition_reads(insn.cond, &supported);
            if (!supported) {
                return fail(kDiagCodeFormUnsupported,
                            "conditional branch condition is not in the "
                            "shared CF/ZF/SF/OF table");
            }
            result.flags.read = read;
            direct();
            break;
        }
        case Op::Call: {
            if (!shared_direct_branch_form(insn)) {
                return fail(kDiagCodeFormUnsupported,
                            "only a direct call rel32 target is in the shared "
                            "call table; indirect and far calls are outside");
            }
            structural(StructuralKind::CallDirect);
            // The fixed 03-S2a I32/EAX call-result assumption clears the
            // tracked flags at a call boundary; consuming them after the call
            // without a redefinition is detected by the shared dataflow.
            result.flags.undefined = kSharedTrackedFlags;
            break;
        }
        case Op::Ret: {
            if (insn.operand_count == 0) {
                structural(StructuralKind::Ret);
                break;
            }
            if (insn.operand_count == 1) {
                const Operand& imm = insn.operands[0];
                if (imm.kind != OperandKind::Imm || imm.width_bits != 16 ||
                    imm.imm_width_bits != 16 || imm.imm_relative) {
                    return fail(kDiagCodeFormUnsupported,
                                "only ret and ret imm16 are supported");
                }
                structural(StructuralKind::RetImm);
                break;
            }
            return fail(kDiagCodeFormUnsupported,
                        "only ret and ret imm16 are supported");
        }
        case Op::Unclassified:
            return fail(kDiagCodeOpUnclassified,
                        "decoded instruction is not in the shared normalized "
                        "op table");
        default:
            return fail(kDiagCodeFormUnsupported,
                        "instruction form is outside the shared body table");
    }

    *out = std::move(result);
    return true;
}

bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      std::span<const abi::CodeRange> normal_ranges,
                      FunctionAnalysis* out, Diagnostic* diagnostic) {
    auto fail_function = [&](const char* code_name, std::string form,
                             std::string reason) {
        return shared_fail(
            diagnostic, shared_function_diagnostic(code_name, std::move(form),
                                                   std::move(reason),
                                                   function_ea));
    };
    auto fail_insn = [&](const ValidatedInsn& validated, std::string reason) {
        return shared_fail(
            diagnostic, shared_diagnostic(validated.insn, kDiagCodeFormUnsupported,
                                          std::move(reason), {}, function_ea));
    };
    if (out == nullptr) {
        return fail_function(kDiagCodeFormUnsupported, "function_analysis",
                             "analyze_function requires a non-null output "
                             "pointer");
    }
    if (function_ea == 0) {
        return fail_function(kDiagCodeFormUnsupported, "function_ea",
                             "analyze_function requires a non-zero function "
                             "EA; 0 is the reserved null guest_fn32");
    }
    if (code.empty()) {
        return fail_function(kDiagCodeDecodeError, "decode_error",
                             "empty guest code range produced no instruction");
    }

    FunctionAnalysis result;
    static constexpr CfgDiagnosticForms kForms{
        "gen_instruction", "gen_branch_target", "gen_branch_fallthrough",
        "gen_terminator", "gen_unreachable", "gen_function_range"};
    if (!build_cfg(code, function_ea, normal_ranges,
                   &classify_shared_instruction, kForms, &result.cfg,
                   diagnostic)) {
        return false;
    }
    // R2 S1a identity/windows: only the actual analyzed normal window is
    // stored (the shared analyzer has no exclusion input). The result is
    // local, so a later failure leaves *out untouched.
    result.function_ea = function_ea;
    result.normal_ranges.assign(normal_ranges.begin(), normal_ranges.end());

    result.insns.reserve(result.cfg.insns.size());
    for (const CfgInsn& entry : result.cfg.insns) {
        ValidatedInsn validated;
        Diagnostic error;
        if (!validate_instruction(entry.insn, &validated, &error, {},
                                  function_ea)) {
            if (diagnostic != nullptr) {
                *diagnostic = std::move(error);
            }
            return false;
        }
        result.insns.push_back(std::move(validated));
    }

    if (result.insns.size() < 2 ||
        result.insns[0].structure != StructuralKind::PushEbp ||
        result.insns[1].structure != StructuralKind::SetFrameBase) {
        return fail_function(kDiagCodeFormUnsupported, "frame_prologue",
                             "the shared function table requires the standard "
                             "EBP frame beginning with push ebp; mov ebp,esp");
    }

    // 03-S2a function-level call cluster validation. Each CallDirect consumes
    // the immediately preceding same-block run of PushCallArg instructions
    // (args[0] = last push = stack_off 0) and at most one immediately
    // following AddEspImm cleanup. Any push/add esp not consumed this way is
    // rejected: the new structural forms must not become arbitrary guest
    // stack writes.
    std::vector<DirectCallFact> direct_calls;
    for (const CfgBlock& block : result.cfg.blocks) {
        const std::vector<std::size_t>& indices = block.insn_indices;
        std::vector<u8> consumed(indices.size(), 0);
        for (std::size_t pos = 0; pos < indices.size(); ++pos) {
            const ValidatedInsn& call_validated = result.insns[indices[pos]];
            if (call_validated.structure != StructuralKind::CallDirect) {
                continue;
            }
            DirectCallFact fact;
            fact.call_ea = call_validated.insn.ea;
            fact.target_ea = call_validated.insn.branch_target.value_or(0);
            // Walk backwards over the adjacent PushCallArg run. The first push
            // seen is the last push executed = args[0].
            for (std::size_t back = pos; back > 0; --back) {
                const std::size_t push_pos = back - 1;
                const ValidatedInsn& push_validated =
                    result.insns[indices[push_pos]];
                if (push_validated.structure != StructuralKind::PushCallArg) {
                    break;
                }
                const Operand& source = push_validated.insn.operands[0];
                CallArgSource arg;
                arg.push_ea = push_validated.insn.ea;
                if (source.kind == OperandKind::Reg && shared_is_gpr32(source)) {
                    arg.kind = CallArgSource::Kind::Gpr;
                    arg.gpr = static_cast<Gpr32>(source.reg.index);
                } else if (source.kind == OperandKind::Imm) {
                    arg.kind = CallArgSource::Kind::Imm32;
                    arg.imm = static_cast<u32>(source.imm);
                } else {
                    return fail_insn(push_validated,
                                     "call-argument push has an unsupported "
                                     "source");
                }
                fact.args.push_back(arg);
                consumed[push_pos] = 1;
            }
            if (pos + 1 < indices.size() &&
                result.insns[indices[pos + 1]].structure ==
                    StructuralKind::AddEspImm) {
                const ValidatedInsn& add_validated =
                    result.insns[indices[pos + 1]];
                fact.has_cleanup = true;
                fact.cleanup_ea = add_validated.insn.ea;
                fact.cleanup_bytes =
                    static_cast<u32>(add_validated.insn.operands[1].imm);
                consumed[pos + 1] = 1;
            }
            direct_calls.push_back(std::move(fact));
        }
        for (std::size_t pos = 0; pos < indices.size(); ++pos) {
            if (consumed[pos] != 0) {
                continue;
            }
            const ValidatedInsn& validated = result.insns[indices[pos]];
            if (validated.structure == StructuralKind::PushCallArg) {
                return fail_insn(
                    validated,
                    "call-argument push is not part of the adjacent push run "
                    "immediately before a direct call in this basic block");
            }
            if (validated.structure == StructuralKind::AddEspImm) {
                return fail_insn(
                    validated,
                    "add esp,imm is not the single cleanup immediately after a "
                    "direct call in this basic block");
            }
        }
    }

    std::vector<LocalSlotFact> local_slots;
    auto find_local = [&](std::int32_t disp) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < local_slots.size(); ++i) {
            if (local_slots[i].ebp_disp == disp) {
                return i;
            }
        }
        return std::nullopt;
    };
    for (const ValidatedInsn& validated : result.insns) {
        if (!validated.mem.has_value() ||
            validated.mem->kind != ValidatedMemKind::StackLocal) {
            continue;
        }
        const std::int32_t disp = validated.mem->disp;
        const u8 width = validated.mem->width_bits;
        const std::optional<std::size_t> existing = find_local(disp);
        if (!existing.has_value()) {
            LocalSlotFact fact;
            fact.ebp_disp = disp;
            fact.width_bits = width;
            local_slots.push_back(fact);
        } else if (width > local_slots[*existing].width_bits) {
            local_slots[*existing].width_bits = width;
        }
    }

    struct State {
        std::array<u8, 8> defined{};
        std::array<u8, 8> written{};
        std::array<u8, 8> restored{};
        std::vector<u8> saved;
        bool frame_pushed = false;
        bool frame_ready = false;
        bool frame_popped = false;
        FlagsMask flags_defined = 0;
        std::vector<u8> local_defined;
    };

    auto same_state = [](const State& a, const State& b) {
        return a.defined == b.defined && a.written == b.written &&
               a.restored == b.restored && a.saved == b.saved &&
               a.frame_pushed == b.frame_pushed &&
               a.frame_ready == b.frame_ready &&
               a.frame_popped == b.frame_popped &&
               a.flags_defined == b.flags_defined &&
               a.local_defined == b.local_defined;
    };
    auto meet_state = [](const State& a, const State& b, State* merged) {
        if (a.frame_pushed != b.frame_pushed ||
            a.frame_ready != b.frame_ready ||
            a.frame_popped != b.frame_popped || a.saved != b.saved) {
            return false;
        }
        State result_state;
        for (std::size_t i = 0; i < 8; ++i) {
            result_state.defined[i] =
                static_cast<u8>(a.defined[i] & b.defined[i]);
            result_state.written[i] =
                static_cast<u8>(a.written[i] & b.written[i]);
            result_state.restored[i] =
                static_cast<u8>(a.restored[i] & b.restored[i]);
        }
        result_state.saved = a.saved;
        result_state.frame_pushed = a.frame_pushed;
        result_state.frame_ready = a.frame_ready;
        result_state.frame_popped = a.frame_popped;
        result_state.flags_defined = a.flags_defined & b.flags_defined;
        result_state.local_defined.resize(a.local_defined.size());
        for (std::size_t i = 0; i < a.local_defined.size(); ++i) {
            result_state.local_defined[i] =
                static_cast<u8>(a.local_defined[i] & b.local_defined[i]);
        }
        *merged = std::move(result_state);
        return true;
    };

    auto process_block = [&](const CfgBlock& block, State state,
                             std::array<bool, 8>* live_in,
                             Diagnostic* error,
                             std::vector<InsnDefinednessFact>* recorded_facts,
                             std::vector<u8>* recorded_flags)
        -> std::optional<State> {
        auto fail_at = [&](const ValidatedInsn& validated,
                           const char* code_name, std::string reason) {
            if (error != nullptr) {
                *error = shared_diagnostic(validated.insn, code_name,
                                           std::move(reason), {}, function_ea);
            }
            return std::nullopt;
        };
        for (std::size_t idx : block.insn_indices) {
            const ValidatedInsn& validated = result.insns[idx];
            const DecodedInsn& insn = validated.insn;
            InsnDefinednessFact* definedness =
                recorded_facts != nullptr ? &(*recorded_facts)[idx] : nullptr;
            if (definedness != nullptr) {
                definedness->ea = insn.ea;
                definedness->gpr_defined_before = state.defined;
                definedness->flags_defined_before = state.flags_defined;
                definedness->gpr_reads.clear();
                definedness->flags_read =
                    validated.flags.read & kSharedTrackedFlags;
                definedness->flags_missing =
                    definedness->flags_read & ~state.flags_defined;
                definedness->local_accesses.clear();
                definedness->after_restore_uses.clear();
                if (recorded_flags != nullptr) {
                    (*recorded_flags)[idx] = 1;
                }
            }
            auto record_gpr_read = [&](u8 index, u8 byte_offset, u8 width_bits,
                                       u8 mask) {
                if (definedness == nullptr) {
                    return;
                }
                const std::optional<abi::Reg> reg =
                    shared_abi_reg_for_gpr32(index);
                if (!reg.has_value()) {
                    return;
                }
                GprReadDefinednessFact fact;
                fact.reg = *reg;
                fact.width_bits = width_bits;
                fact.byte_offset = byte_offset;
                fact.missing_mask =
                    static_cast<u8>(mask & ~state.defined[index]);
                definedness->gpr_reads.push_back(fact);
            };
            auto record_after_restore = [&](u8 index, bool write,
                                            u8 byte_offset, u8 width_bits) {
                if (definedness == nullptr) {
                    return;
                }
                const std::optional<abi::Reg> reg =
                    shared_abi_reg_for_gpr32(index);
                if (!reg.has_value()) {
                    return;
                }
                GprUseAfterRestoreFact fact;
                fact.reg = *reg;
                fact.write = write;
                fact.byte_offset = byte_offset;
                fact.width_bits = width_bits;
                definedness->after_restore_uses.push_back(fact);
            };
            if (validated.role == InsnRole::Structural) {
                switch (validated.structure) {
                    case StructuralKind::PushEbp:
                        if (state.frame_pushed || state.frame_ready ||
                            state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "push ebp appears outside the "
                                           "standard frame prologue");
                        }
                        state.frame_pushed = true;
                        break;
                    case StructuralKind::SetFrameBase:
                        if (!state.frame_pushed || state.frame_ready ||
                            state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "mov ebp,esp appears outside the "
                                           "standard frame prologue");
                        }
                        state.frame_ready = true;
                        break;
                    case StructuralKind::SubEspImm:
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "sub esp,imm appears outside the "
                                           "standard frame body");
                        }
                        break;
                    case StructuralKind::PushCallArg: {
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "call-argument push appears outside "
                                           "the standard frame body");
                        }
                        const Operand& source = insn.operands[0];
                        if (source.kind == OperandKind::Reg &&
                            shared_is_gpr32(source)) {
                            const u8 reg = source.reg.index;
                            const u8 mask = shared_reg_mask(32, 0);
                            record_gpr_read(reg, 0, 32, mask);
                            if (state.restored[reg] != 0) {
                                record_after_restore(reg, false, 0, 32);
                            }
                            if (live_in != nullptr &&
                                (state.defined[reg] & mask) != mask) {
                                (*live_in)[reg] = true;
                            }
                        }
                        break;
                    }
                    case StructuralKind::CallDirect: {
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "call appears outside the standard "
                                           "frame body");
                        }
                        // Fixed 03-S2a closed-table assumption: the callee
                        // returns I32 in EAX. Other GPRs' defined/written state
                        // is left unchanged: 02 does not simulate caller-saved
                        // clobber, and the S2a-2 generator verifies the target
                        // ABI (return I32/{EAX}, writes == {EAX}).
                        state.defined[static_cast<u8>(Gpr32::Eax)] = 0x0Fu;
                        state.written[static_cast<u8>(Gpr32::Eax)] = 1;
                        break;
                    }
                    case StructuralKind::AddEspImm:
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "add esp,imm appears outside the "
                                           "standard frame body");
                        }
                        break;
                    case StructuralKind::PushCalleeSaved: {
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "callee-saved save appears outside "
                                           "the standard frame body");
                        }
                        const u8 reg = insn.operands[0].reg.index;
                        if (!shared_is_callee_saved_index(reg)) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "push is not a supported "
                                           "callee-saved register");
                        }
                        if (state.restored[reg] != 0) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "callee-saved register is saved "
                                           "again after its restore");
                        }
                        if (state.written[reg] != 0) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "callee-saved register is saved "
                                           "after a write; the shared table "
                                           "saves the incoming value first");
                        }
                        if (std::find(state.saved.begin(), state.saved.end(),
                                      reg) != state.saved.end()) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "callee-saved register is saved "
                                           "twice");
                        }
                        state.saved.push_back(reg);
                        break;
                    }
                    case StructuralKind::PopCalleeSaved: {
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "callee-saved restore appears "
                                           "outside the standard frame body");
                        }
                        const u8 reg = insn.operands[0].reg.index;
                        if (!shared_is_callee_saved_index(reg)) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "pop is not a supported "
                                           "callee-saved register");
                        }
                        if (state.saved.empty() ||
                            state.saved.back() != reg) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "callee-saved restore does not "
                                           "match the LIFO save order");
                        }
                        state.saved.pop_back();
                        state.restored[reg] = 1;
                        state.written[reg] = 1;
                        state.defined[reg] = 0x0Fu;
                        break;
                    }
                    case StructuralKind::RestoreStack:
                        if (!state.frame_ready || state.frame_popped ||
                            !state.saved.empty()) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "mov esp,ebp appears before all "
                                           "callee-saved registers are "
                                           "restored or outside the epilogue");
                        }
                        break;
                    case StructuralKind::PopEbp:
                        if (!state.frame_ready || state.frame_popped ||
                            !state.saved.empty()) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "pop ebp appears before all "
                                           "callee-saved registers are "
                                           "restored or outside the epilogue");
                        }
                        state.frame_popped = true;
                        break;
                    case StructuralKind::Ret:
                    case StructuralKind::RetImm:
                        if (!state.frame_ready || !state.frame_popped) {
                            return fail_at(validated, kDiagCodeFormUnsupported,
                                           "ret appears outside the standard "
                                           "pop ebp epilogue");
                        }
                        break;
                    default:
                        return fail_at(validated, kDiagCodeFormUnsupported,
                                       "structural form is outside the shared "
                                       "frame table");
                }
                state.flags_defined |=
                    validated.flags.written & kSharedTrackedFlags;
                state.flags_defined &=
                    ~(validated.flags.undefined & kSharedTrackedFlags);
                continue;
            }
            if (validated.role != InsnRole::Direct) {
                return fail_at(validated, kDiagCodeFormUnsupported,
                               "instruction role is outside the shared "
                               "direct table");
            }
            if (!state.frame_ready || state.frame_popped) {
                return fail_at(validated, kDiagCodeFormUnsupported,
                               "instruction appears outside the standard EBP "
                               "frame body");
            }
            if (insn.op == Op::Nop) {
                continue;
            }

            for (const ValidatedRegEffect& effect : validated.regs) {
                const u8 index = static_cast<u8>(effect.gpr);
                if (index >= 8) {
                    return fail_at(validated, kDiagCodeFormUnsupported,
                                   "register effect names an invalid GPR");
                }
                const u8 mask =
                    shared_reg_mask(effect.width_bits, effect.byte_offset);
                if (effect.read) {
                    record_gpr_read(index, effect.byte_offset,
                                    effect.width_bits, mask);
                    if (state.restored[index] != 0) {
                        record_after_restore(index, false,
                                             effect.byte_offset,
                                             effect.width_bits);
                    }
                    if (live_in != nullptr &&
                        (state.defined[index] & mask) != mask) {
                        (*live_in)[index] = true;
                    }
                }
                if (effect.write) {
                    if (state.restored[index] != 0) {
                        record_after_restore(index, true, effect.byte_offset,
                                             effect.width_bits);
                    }
                    state.defined[index] =
                        static_cast<u8>(state.defined[index] | mask);
                    state.written[index] = 1;
                }
            }

            if (validated.mem.has_value() &&
                validated.mem->kind == ValidatedMemKind::StackLocal) {
                const std::optional<std::size_t> local =
                    find_local(validated.mem->disp);
                if (!local.has_value()) {
                    return fail_at(validated, kDiagCodeFormUnsupported,
                                   "host-local slot was not collected");
                }
                const u8 mask = shared_local_mask(validated.mem->width_bits);
                if (definedness != nullptr) {
                    LocalAccessDefinednessFact fact;
                    fact.ebp_disp = validated.mem->disp;
                    fact.width_bits = validated.mem->width_bits;
                    fact.read = !validated.mem->write;
                    fact.write = validated.mem->write;
                    fact.defined_before_mask =
                        state.local_defined[*local];
                    fact.missing_mask =
                        fact.read ? static_cast<u8>(
                                        mask & ~state.local_defined[*local])
                                  : 0;
                    definedness->local_accesses.push_back(fact);
                }
                if (validated.mem->write) {
                    state.local_defined[*local] = static_cast<u8>(
                        state.local_defined[*local] | mask);
                }
            }

            state.flags_defined |= validated.flags.written & kSharedTrackedFlags;
            state.flags_defined &=
                ~(validated.flags.undefined & kSharedTrackedFlags);
        }
        return state;
    };

    std::vector<std::optional<State>> in_states(result.cfg.blocks.size());
    if (result.cfg.entry_block >= in_states.size()) {
        return fail_function(kDiagCodeFormUnsupported, "cfg_entry",
                             "CFG entry block is out of range");
    }
    State initial;
    initial.local_defined.assign(local_slots.size(), 0);
    in_states[result.cfg.entry_block] = initial;
    std::vector<std::size_t> worklist{result.cfg.entry_block};
    std::vector<bool> queued(result.cfg.blocks.size(), false);
    queued[result.cfg.entry_block] = true;
    std::size_t iterations = 0;
    while (!worklist.empty()) {
        if (++iterations > 100000) {
            return fail_function(kDiagCodeFormUnsupported, "cfg_dataflow",
                                 "shared CFG dataflow did not converge");
        }
        const std::size_t block_index = worklist.back();
        worklist.pop_back();
        queued[block_index] = false;
        Diagnostic error;
        const std::optional<State> out_state = process_block(
            result.cfg.blocks[block_index], *in_states[block_index], nullptr,
            &error, nullptr, nullptr);
        if (!out_state.has_value()) {
            if (diagnostic != nullptr) {
                *diagnostic = std::move(error);
            }
            return false;
        }
        for (std::size_t successor : result.cfg.blocks[block_index].successors) {
            if (!in_states[successor].has_value()) {
                in_states[successor] = *out_state;
                if (!queued[successor]) {
                    queued[successor] = true;
                    worklist.push_back(successor);
                }
            } else {
                State merged;
                if (!meet_state(*in_states[successor], *out_state, &merged)) {
                    return fail_function(
                        kDiagCodeFormUnsupported, "cfg_join",
                        "CFG paths join with different frame/callee-saved "
                        "state at " +
                            shared_format_ea(
                                result.cfg.blocks[successor].begin));
                }
                if (!same_state(merged, *in_states[successor])) {
                    in_states[successor] = std::move(merged);
                    if (!queued[successor]) {
                        queued[successor] = true;
                        worklist.push_back(successor);
                    }
                }
            }
        }
    }

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written_at_ret_union{};
    std::array<bool, 8> written_at_ret_intersection{};
    bool have_return = false;
    // R2 S1b: record per-instruction definedness during this deterministic
    // replay from the converged block in-states. This is not a second fixed
    // point or classification pass: process_block already replays each block
    // once here to collect entry_live_in/return state.
    std::vector<InsnDefinednessFact> insn_definedness(result.insns.size());
    std::vector<u8> insn_definedness_recorded(result.insns.size(), 0);
    for (std::size_t block_index = 0; block_index < result.cfg.blocks.size();
         ++block_index) {
        if (!in_states[block_index].has_value()) {
            return fail_function(kDiagCodeFormUnsupported, "cfg_state",
                                 "reachable block has no dataflow state at " +
                                     shared_format_ea(
                                         result.cfg.blocks[block_index].begin));
        }
        Diagnostic error;
        const std::optional<State> out_state = process_block(
            result.cfg.blocks[block_index], *in_states[block_index], &live_in,
            &error, &insn_definedness, &insn_definedness_recorded);
        if (!out_state.has_value()) {
            if (diagnostic != nullptr) {
                *diagnostic = std::move(error);
            }
            return false;
        }
        if (result.cfg.blocks[block_index].insn_indices.empty()) {
            continue;
        }
        const std::size_t last_index =
            result.cfg.blocks[block_index].insn_indices.back();
        const StructuralKind structure = result.insns[last_index].structure;
        if (structure != StructuralKind::Ret &&
            structure != StructuralKind::RetImm) {
            continue;
        }
        for (std::size_t i = 0; i < 8; ++i) {
            if (out_state->written[i] == 0) {
                continue;
            }
            written_at_ret_union[i] = true;
            if (!have_return) {
                written_at_ret_intersection[i] = true;
            }
        }
        if (have_return) {
            for (std::size_t i = 0; i < 8; ++i) {
                written_at_ret_intersection[i] =
                    static_cast<bool>(written_at_ret_intersection[i] &&
                                      out_state->written[i] != 0);
            }
        }
        have_return = true;
    }
    for (std::size_t i = 0; i < insn_definedness_recorded.size(); ++i) {
        if (insn_definedness_recorded[i] == 0) {
            return fail_function(
                kDiagCodeFormUnsupported, "insn_definedness",
                "CFG instruction at " +
                    shared_format_ea(result.insns[i].insn.ea) +
                    " has no definedness fact");
        }
    }
    if (!have_return) {
        return fail_function(kDiagCodeFormUnsupported, "normal_returns",
                             "the shared function table requires at least "
                             "one normal return");
    }

    FunctionFacts facts;
    facts.local_slots = std::move(local_slots);
    facts.direct_calls = std::move(direct_calls);
    facts.insn_definedness = std::move(insn_definedness);
    facts.stack_base_model = StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    // Canonical windows mirror (the projection uses FunctionAnalysis windows;
    // the shared analyzer has no EH exclusions).
    facts.eh_region.normal_code_windows = result.normal_ranges;
    facts.eh_region.excluded_ranges = result.excluded_ranges;

    for (const ValidatedInsn& validated : result.insns) {
        if (validated.structure == StructuralKind::PushCalleeSaved) {
            SavedRestored saved;
            const u8 reg_index = validated.insn.operands[0].reg.index;
            saved.reg =
                shared_abi_reg_for_gpr32(reg_index).value_or(abi::Reg::NONE);
            saved.save_ea = validated.insn.ea;
            for (const ValidatedInsn& other : result.insns) {
                if (other.structure == StructuralKind::PopCalleeSaved &&
                    other.insn.operands[0].reg.index == reg_index) {
                    saved.restore_eas.push_back(other.insn.ea);
                }
            }
            facts.saved_restored.push_back(std::move(saved));
        }
        if (validated.mem.has_value()) {
            if (validated.mem->kind == ValidatedMemKind::StackArg &&
                !validated.mem->write) {
                bool duplicate = false;
                for (const StackArgRead& existing : facts.stack_arg_reads) {
                    if (existing.ebp_relative &&
                        existing.ebp_disp ==
                            static_cast<u32>(validated.mem->disp) &&
                        existing.width_bits == validated.mem->width_bits) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) {
                    StackArgRead read;
                    read.address = 0;
                    read.width_bits = validated.mem->width_bits;
                    read.written_before_read = false;
                    read.byval_copy = false;
                    read.object_field = false;
                    read.ebp_relative = true;
                    read.ebp_disp = static_cast<u32>(validated.mem->disp);
                    facts.stack_arg_reads.push_back(read);
                }
            }
            if (validated.mem->kind == ValidatedMemKind::General &&
                !validated.mem->write) {
                MemoryRead read;
                read.ea = validated.insn.ea;
                read.base = shared_abi_reg_for_gpr32(
                                static_cast<u8>(validated.mem->base))
                                .value_or(abi::Reg::NONE);
                read.disp = static_cast<u32>(validated.mem->disp);
                read.width_bits = validated.mem->width_bits;
                read.has_index = validated.mem->has_index;
                if (validated.mem->has_index) {
                    read.index = shared_abi_reg_for_gpr32(
                                     static_cast<u8>(validated.mem->index))
                                     .value_or(abi::Reg::NONE);
                    read.scale = validated.mem->scale;
                }
                facts.memory_reads.push_back(read);
            }
            // Canonical EBP-relative frame access facts. The shared table only
            // accepts fixed EBP locals/stack arguments (no index, no ESP
            // relative forms), so these are always Fixed; index/dynamic forms
            // are never folded into a fixed slot.
            if (validated.mem->kind == ValidatedMemKind::StackLocal ||
                validated.mem->kind == ValidatedMemKind::StackArg) {
                FrameAccessFact access;
                access.source_ea = validated.insn.ea;
                access.kind = validated.mem->write
                                  ? FrameAccessKind::Write
                                  : FrameAccessKind::Read;
                access.base = abi::Reg::EBP;
                access.disp = validated.mem->disp;
                access.has_index = false;
                access.scale = 1;
                access.width_bits = validated.mem->width_bits;
                access.resolution = FrameAccessResolution::Fixed;
                access.dynamic_address = false;
                access.fail_closed = false;
                access.stack_arg =
                    validated.mem->kind == ValidatedMemKind::StackArg;
                facts.frame_accesses.push_back(std::move(access));
            }
        }
        facts.flags_read |= validated.flags.read;
        facts.flags_written |= validated.flags.written;
        facts.flags_undefined |= validated.flags.undefined;
        if (validated.insn.op == Op::Jmp || validated.insn.op == Op::Jcc) {
            BranchFact branch;
            branch.ea = validated.insn.ea;
            branch.target = validated.insn.branch_target.value_or(0);
            branch.conditional = validated.insn.op == Op::Jcc;
            branch.condition = validated.insn.cond;
            facts.branches.push_back(branch);
        }
    }

    for (const CfgBlock& block : result.cfg.blocks) {
        CfgBlockFact block_fact;
        block_fact.begin = block.begin;
        block_fact.end = block.end;
        for (std::size_t successor : block.successors) {
            block_fact.successors.push_back(
                result.cfg.blocks[successor].begin);
        }
        facts.cfg_blocks.push_back(std::move(block_fact));
    }
    facts.normal_returns = collect_normal_returns(result.cfg);

    abi::RegSet saved_regs;
    for (const SavedRestored& saved : facts.saved_restored) {
        saved_regs.add(saved.reg);
    }
    for (std::size_t i = 0; i < 8; ++i) {
        const std::optional<abi::Reg> reg =
            shared_abi_reg_for_gpr32(static_cast<u8>(i));
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[i]) {
            facts.entry_live_in.add(*reg);
        }
        if (written_at_ret_union[i] && !saved_regs.contains(*reg)) {
            facts.exit_writes.add(*reg);
        }
        if (written_at_ret_intersection[i] && !saved_regs.contains(*reg)) {
            facts.return_defs.add(*reg);
        }
    }

    result.facts = std::move(facts);
    *out = std::move(result);
    return true;
}

bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      FunctionAnalysis* out, Diagnostic* diagnostic) {
    const abi::CodeRange range{
        function_ea,
        static_cast<guest_ea>(function_ea + static_cast<guest_ea>(code.size())),
        0, abi::RangeRole::NormalBody};
    return analyze_function(code, function_ea,
                            std::span<const abi::CodeRange>(&range, 1), out,
                            diagnostic);
}

}  // namespace age::engine::codegen
