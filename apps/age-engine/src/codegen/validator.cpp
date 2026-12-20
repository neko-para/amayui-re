// Shared whole-function constraints over a built CFG / AbiFacts.
#include "codegen/validator.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "codegen/emit_util.h"
#include "codegen/result.h"

namespace age::engine::codegen {
namespace {

bool reg_sets_equal(const abi::RegSet& a, const abi::RegSet& b) {
    return a == b;
}

}  // namespace

std::vector<NormalReturn> collect_normal_returns(const Cfg& cfg) {
    // A direct jmp to an out-of-body target is a tail-jump return. The CFG
    // models it as a terminal block with no in-function successor.
    std::vector<guest_ea> tail_jmp_eas;
    for (const CfgBlock& block : cfg.blocks) {
        if (block.insn_indices.empty() || !block.successors.empty()) {
            continue;
        }
        const CfgInsn& last = cfg.insns[block.insn_indices.back()];
        if (last.insn.op == Op::Jmp) {
            tail_jmp_eas.push_back(last.insn.ea);
        }
    }
    std::vector<NormalReturn> returns;
    for (const CfgInsn& entry : cfg.insns) {
        const bool is_ret =
            entry.facts.structure == StructuralKind::Ret ||
            entry.facts.structure == StructuralKind::RetImm;
        const bool is_tail_jmp =
            std::find(tail_jmp_eas.begin(), tail_jmp_eas.end(),
                      entry.insn.ea) != tail_jmp_eas.end();
        if (!is_ret && !is_tail_jmp) {
            continue;
        }
        NormalReturn normal_return;
        normal_return.ea = entry.insn.ea;
        normal_return.ret_imm_bytes =
            entry.facts.structure == StructuralKind::RetImm
                ? static_cast<u16>(entry.insn.operands[0].imm & 0xFFFFu)
                : 0;
        normal_return.tail_jump = is_tail_jmp;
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

constexpr FlagsMask kUnionTrackedFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

std::string union_format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

Diagnostic make_union_insn_diag(const DecodedInsn& insn, const char* code,
                                const char* form, std::string reason,
                                std::optional<guest_ea> fn_ea,
                                std::string module = {}) {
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
    diagnostic.form = form;
    diagnostic.reason =
        "[" + union_format_ea(insn.ea) + "] " + std::move(reason);
    return diagnostic;
}

Diagnostic make_union_fn_diag(const char* code, const char* form,
                              std::string reason, guest_ea fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.form = form;
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

bool union_fail_diag(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

bool union_is_esp(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 &&
           reg.index == static_cast<u8>(Gpr32::Esp);
}

bool union_is_ebp(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 &&
           reg.index == static_cast<u8>(Gpr32::Ebp);
}

bool union_is_gpr32(const Operand& op, u8* index = nullptr) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.reg.index >= 8 || op.width_bits != 32) {
        return false;
    }
    if (index != nullptr) {
        *index = op.reg.index;
    }
    return true;
}

bool union_is_value_gpr32(const Operand& op, u8* index = nullptr) {
    if (!union_is_gpr32(op, index)) {
        return false;
    }
    return !union_is_esp(op.reg) && !union_is_ebp(op.reg);
}

bool union_is_gpr8(const Operand& op, u8* parent = nullptr,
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

bool union_is_callee_saved(u8 index) {
    return index == static_cast<u8>(Gpr32::Ebx) ||
           index == static_cast<u8>(Gpr32::Esi) ||
           index == static_cast<u8>(Gpr32::Edi);
}

std::optional<abi::Reg> union_value_reg(u8 index) {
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

abi::Reg union_any_reg(u8 index) {
    switch (index) {
        case static_cast<u8>(Gpr32::Eax): return abi::Reg::EAX;
        case static_cast<u8>(Gpr32::Ecx): return abi::Reg::ECX;
        case static_cast<u8>(Gpr32::Edx): return abi::Reg::EDX;
        case static_cast<u8>(Gpr32::Ebx): return abi::Reg::EBX;
        case static_cast<u8>(Gpr32::Esp): return abi::Reg::ESP;
        case static_cast<u8>(Gpr32::Ebp): return abi::Reg::EBP;
        case static_cast<u8>(Gpr32::Esi): return abi::Reg::ESI;
        case static_cast<u8>(Gpr32::Edi): return abi::Reg::EDI;
        default: return abi::Reg::NONE;
    }
}

u8 union_reg_mask(u8 width_bits, u8 byte_offset) {
    u8 mask = 0x0F;
    if (width_bits == 8) {
        mask = 0x01;
    } else if (width_bits == 16) {
        mask = 0x03;
    }
    return static_cast<u8>((mask << byte_offset) & 0x0Fu);
}

u8 union_local_mask(u8 width_bits) {
    if (width_bits == 8) {
        return 0x01;
    }
    if (width_bits == 16) {
        return 0x03;
    }
    return 0x0F;
}

bool union_immediate_matches(const Operand& op, u8 width_bits) {
    if (op.kind != OperandKind::Imm || op.imm_relative ||
        op.width_bits != width_bits) {
        return false;
    }
    if (width_bits == 32) {
        return op.imm_width_bits == 8 || op.imm_width_bits == 32;
    }
    return op.imm_width_bits == width_bits;
}

// Function-entry MSVC hotpatch nop: the 2-byte `mov edi,edi` (`8B FF` or
// `89 FF`) with no legacy prefixes. Only the decoded form is checked here; the
// function-entry EA restriction is applied in classify_union_callback and the
// standard EBP prologue requirement in recognize_function_structure.
bool union_is_hotpatch_entry_nop_form(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.length != 2 ||
        insn.encoding != InstructionEncoding::Legacy ||
        insn.operand_count != 2) {
        return false;
    }
    if (insn.legacy_prefix_count != 0 || insn.rep != 0 || insn.lock ||
        insn.seg_override != SegOverride::None ||
        insn.operand_size_override || insn.address_size_override ||
        insn.has_other_prefix) {
        return false;
    }
    u8 dst = 0;
    u8 src = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) ||
        !union_is_gpr32(insn.operands[1], &src)) {
        return false;
    }
    return dst == static_cast<u8>(Gpr32::Edi) &&
           src == static_cast<u8>(Gpr32::Edi);
}

bool union_direct_branch_form(const DecodedInsn& insn) {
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

FlagsMask union_condition_reads(Cond cond, bool* supported) {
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

void union_add_effect(InsnEffects& result, u8 gpr, u8 width_bits,
                      u8 byte_offset, bool read, bool write) {
    ValidatedRegEffect effect;
    effect.gpr = static_cast<Gpr32>(gpr);
    effect.width_bits = width_bits;
    effect.byte_offset = byte_offset;
    effect.read = read;
    effect.write = write;
    result.regs.push_back(effect);
}

void union_add_mem_address_reads(InsnEffects& result,
                                 const ValidatedMemAccess& mem) {
    if (mem.has_base) {
        const u8 base = static_cast<u8>(mem.base);
        if (base != static_cast<u8>(Gpr32::Ebp) &&
            base != static_cast<u8>(Gpr32::Esp)) {
            union_add_effect(result, base, 32, 0, true, false);
        }
    }
    if (mem.has_index) {
        const u8 index = static_cast<u8>(mem.index);
        if (index != static_cast<u8>(Gpr32::Ebp) &&
            index != static_cast<u8>(Gpr32::Esp)) {
            union_add_effect(result, index, 32, 0, true, false);
        }
    }
}

bool classify_union_memory(const Operand& op, u8 width_bits, bool read,
                           bool write, ValidatedMemAccess* out,
                           const char** code, std::string* reason) {
    auto fail_parse = [&](const char* c, std::string r) {
        if (code != nullptr) {
            *code = c;
        }
        if (reason != nullptr) {
            *reason = std::move(r);
        }
        return false;
    };
    if (op.kind != OperandKind::Mem) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "expected a memory operand");
    }
    if (op.width_bits != width_bits) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "memory operand width does not match the access");
    }
    if (width_bits != 8 && width_bits != 32) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "only 8-bit and 32-bit memory accesses are in the "
                          "unified table");
    }
    const MemOperand& mem = op.mem;
    if (mem.address_width_bits != 32) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "memory address width must be 32 bits");
    }
    if (mem.has_base) {
        if (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory base must be a 32-bit GPR");
        }
        if (union_is_esp(mem.base)) {
            return fail_parse(kDiagCodeEspUnsupported,
                              "ESP-relative memory is outside the unified "
                              "table (no 05 FramePlan)");
        }
    }
    if (mem.has_index) {
        if (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory index must be a 32-bit GPR");
        }
        if (union_is_esp(mem.index) || union_is_ebp(mem.index)) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "ESP/EBP cannot be a memory index");
        }
        if (mem.scale != 1 && mem.scale != 2 && mem.scale != 4 &&
            mem.scale != 8) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory index scale must be 1/2/4/8");
        }
    }
    const std::int64_t raw_disp = mem.has_disp ? mem.disp : 0;

    ValidatedMemAccess access;
    access.width_bits = width_bits;
    access.read = read;
    access.write = write;
    access.has_base = mem.has_base;
    if (mem.has_base) {
        access.base = static_cast<Gpr32>(mem.base.index);
    }
    access.has_index = mem.has_index;
    if (mem.has_index) {
        access.index = static_cast<Gpr32>(mem.index.index);
        access.scale = mem.scale;
    }
    if (mem.has_base) {
        if (raw_disp < static_cast<std::int64_t>(
                           std::numeric_limits<std::int32_t>::min()) ||
            raw_disp > static_cast<std::int64_t>(
                           std::numeric_limits<std::int32_t>::max())) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory displacement is outside the signed "
                              "32-bit range");
        }
        access.disp = static_cast<std::int32_t>(raw_disp);
    } else {
        if (mem.has_index) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "absolute memory with an index is not in the "
                              "unified table");
        }
        if (raw_disp < static_cast<std::int64_t>(
                           std::numeric_limits<std::int32_t>::min()) ||
            raw_disp > static_cast<std::int64_t>(0xFFFFFFFFu)) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "absolute memory displacement is outside the "
                              "32-bit guest address range");
        }
        access.disp = static_cast<std::int32_t>(
            static_cast<u32>(static_cast<u64>(raw_disp) & 0xFFFFFFFFu));
        access.kind = ValidatedMemKind::Absolute;
        *out = access;
        return true;
    }
    if (mem.base.index == static_cast<u8>(Gpr32::Ebp)) {
        if (mem.has_index) {
            access.kind = ValidatedMemKind::FrameIndexed;
        } else if (access.disp < 0) {
            access.kind = ValidatedMemKind::StackLocal;
        } else if (access.disp >= 8 &&
                   (width_bits == 32 || (width_bits == 8 && read && !write)) &&
                   ((access.disp - 8) % 4) == 0) {
            // WORKAROUND: a fixed sub-slot read such as `test byte [ebp+8],1`
            // in a deleting destructor still names the 4-byte stack argument
            // at [ebp+8]. The slot identity is the same 4-byte stack slot;
            // StackArgRead records the 4-byte slot width (see
            // record_stack_arg_mem). Existing 32-bit behavior is unchanged.
            access.kind = ValidatedMemKind::StackArg;
        } else {
            access.kind = ValidatedMemKind::FrameOther;
        }
        *out = access;
        return true;
    }
    access.kind = ValidatedMemKind::General;
    *out = access;
    return true;
}

// The single union classifier: shared value/branch/flag table union the
// EH-frame facts table (general/absolute/EBP+index 8/32-bit read/write/RMW,
// lea, fs:[0] moves, opaque direct/register/memory calls, any non-ESP push/pop,
// 16-bit test r16,r16). No WinMain-only capability is added. It fills form
// defaults only; the structure pass rewrites authoritative roles.
bool classify_union_instruction_impl(const DecodedInsn& insn, InsnEffects* out,
                                     const char** code, std::string* reason) {
    auto fail_parse = [&](const char* c, std::string r) {
        if (code != nullptr) {
            *code = c;
        }
        if (reason != nullptr) {
            *reason = std::move(r);
        }
        return false;
    };
    InsnEffects result;
    if (insn.encoding != InstructionEncoding::Legacy) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "non-legacy instruction encoding is outside the "
                          "unified table");
    }
    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "the unified table requires 32-bit guest address "
                          "and stack widths");
    }
    const bool is_16bit_test =
        insn.op == Op::Test && insn.operand_size_override &&
        insn.operand_count == 2 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr16 &&
        insn.operands[0].reg.index < 8 &&
        insn.operands[0].width_bits == 16 &&
        insn.operands[1].kind == OperandKind::Reg &&
        insn.operands[1].reg.cls == RegClass::Gpr16 &&
        insn.operands[1].reg.index < 8 &&
        insn.operands[1].width_bits == 16;
    // Only REP STOSD accepts a rep prefix; every other rep form stays out.
    const bool is_stosd_rep = insn.op == Op::Stosd && insn.rep == 0xF3;
    if (insn.lock || (insn.rep != 0 && !is_stosd_rep) ||
        insn.address_size_override || insn.has_other_prefix ||
        (insn.operand_size_override && !is_16bit_test)) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "legacy prefixes other than the fs segment override "
                          "on fs:[0] moves, the 16-bit register test, and the "
                          "rep prefix on stosd are outside the unified table");
    }
    if (insn.seg_override != SegOverride::None &&
        insn.seg_override != SegOverride::Fs) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "only the fs segment override on fs:[0] moves is "
                          "accepted");
    }
    {
        u32 expected_prefixes = 0;
        if (insn.seg_override != SegOverride::None) {
            ++expected_prefixes;
        }
        if (insn.operand_size_override) {
            ++expected_prefixes;
        }
        if (is_stosd_rep) {
            ++expected_prefixes;
        }
        if (insn.legacy_prefix_count > expected_prefixes) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "extra legacy prefixes are outside the unified "
                              "table");
        }
    }
    if (insn.seg_override == SegOverride::Fs && insn.op != Op::Mov) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "fs segment override is only accepted on the "
                          "fs:[0] moves");
    }

    auto direct = [&]() {
        result.role = InsnRole::Direct;
        result.structure = StructuralKind::None;
    };
    auto handle_memory_source = [&](const Operand& src, u8 width_bits) -> bool {
        ValidatedMemAccess mem;
        if (!classify_union_memory(src, width_bits, true, false, &mem, code,
                                   reason)) {
            return false;
        }
        result.mem = mem;
        union_add_mem_address_reads(result, mem);
        return true;
    };

    switch (insn.op) {
        case Op::Nop: {
            if (insn.operand_count != 0 || insn.length != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only the single-byte nop is accepted");
            }
            direct();
            break;
        }
        case Op::Push: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "push requires one operand");
            }
            const Operand& src = insn.operands[0];
            result.is_push = true;
            if (src.kind == OperandKind::Imm) {
                if (!union_immediate_matches(src, 32)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "push immediate must be a 32-bit "
                                      "non-relative immediate");
                }
                result.push_imm = true;
                result.push_imm_value = static_cast<u32>(src.imm);
            } else if (src.kind == OperandKind::Reg) {
                u8 index = 0;
                if (!union_is_gpr32(src, &index)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "push register must be a 32-bit GPR");
                }
                if (index == static_cast<u8>(Gpr32::Esp)) {
                    return fail_parse(kDiagCodeEspUnsupported,
                                      "push esp is dynamic ESP outside the "
                                      "unified table");
                }
                result.push_reg = true;
                result.push_reg_index = static_cast<Gpr32>(index);
                result.push_ebp = index == static_cast<u8>(Gpr32::Ebp);
                union_add_effect(result, index, 32, 0, true, false);
            } else if (src.kind == OperandKind::Mem) {
                ValidatedMemAccess mem;
                if (!classify_union_memory(src, 32, true, false, &mem, code,
                                           reason)) {
                    return false;
                }
                if (mem.kind != ValidatedMemKind::StackArg) {
                    return fail_parse(
                        kDiagCodeFormUnsupported,
                        "push memory source is outside the unified table (only "
                        "32-bit [ebp+disp] stack arguments are accepted)");
                }
                result.mem = mem;
                union_add_mem_address_reads(result, mem);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "push source is outside the unified table");
            }
            result.role = InsnRole::Structural;
            result.structure = StructuralKind::None;
            break;
        }
        case Op::Pop: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "pop requires one operand");
            }
            u8 index = 0;
            if (!union_is_gpr32(insn.operands[0], &index)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "pop requires a 32-bit GPR operand");
            }
            if (index == static_cast<u8>(Gpr32::Esp)) {
                return fail_parse(kDiagCodeEspUnsupported,
                                  "pop esp is dynamic ESP outside the unified "
                                  "table");
            }
            result.is_pop = true;
            result.pop_reg_index = static_cast<Gpr32>(index);
            result.role = InsnRole::Structural;
            result.structure = StructuralKind::None;
            break;
        }
        case Op::Mov: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mov requires exactly two operands");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (insn.seg_override == SegOverride::Fs) {
                ValidatedMemAccess mem;
                if (dst.kind == OperandKind::Mem &&
                    src.kind == OperandKind::Reg) {
                    u8 reg = 0;
                    if (!union_is_value_gpr32(src, &reg)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov fs:[0],r requires a non-frame "
                                          "32-bit GPR source");
                    }
                    if (!classify_union_memory(dst, 32, false, true, &mem,
                                               code, reason)) {
                        return false;
                    }
                    if (mem.kind != ValidatedMemKind::Absolute ||
                        mem.has_base || mem.has_index || mem.disp != 0) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "fs override is only accepted on "
                                          "the absolute fs:[0] node");
                    }
                    mem.segment = SegOverride::Fs;
                    result.is_fs0 = true;
                    result.fs0_write = true;
                    result.fs0_reg = static_cast<Gpr32>(reg);
                    result.mem = mem;
                    union_add_effect(result, reg, 32, 0, true, false);
                    direct();
                    break;
                }
                if (dst.kind == OperandKind::Reg &&
                    src.kind == OperandKind::Mem) {
                    u8 reg = 0;
                    if (!union_is_value_gpr32(dst, &reg)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov r,fs:[0] requires a non-frame "
                                          "32-bit GPR destination");
                    }
                    if (!classify_union_memory(src, 32, true, false, &mem,
                                               code, reason)) {
                        return false;
                    }
                    if (mem.kind != ValidatedMemKind::Absolute ||
                        mem.has_base || mem.has_index || mem.disp != 0) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "fs override is only accepted on "
                                          "the absolute fs:[0] node");
                    }
                    mem.segment = SegOverride::Fs;
                    result.is_fs0 = true;
                    result.fs0_read = true;
                    result.fs0_reg = static_cast<Gpr32>(reg);
                    result.mem = mem;
                    union_add_effect(result, reg, 32, 0, false, true);
                    direct();
                    break;
                }
                return fail_parse(kDiagCodeFormUnsupported,
                                  "fs override is only accepted on "
                                  "mov r,fs:[0] / mov fs:[0],r");
            }
            if (dst.kind == OperandKind::Reg) {
                u8 dst32 = 0;
                if (union_is_gpr32(dst, &dst32)) {
                    if (dst32 == static_cast<u8>(Gpr32::Ebp) &&
                        src.kind == OperandKind::Reg) {
                        u8 src32 = 0;
                        if (union_is_gpr32(src, &src32) &&
                            src32 == static_cast<u8>(Gpr32::Esp)) {
                            result.is_mov_ebp_esp = true;
                            result.structure = StructuralKind::SetFrameBase;
                            result.role = InsnRole::Structural;
                            break;
                        }
                    }
                    if (dst32 == static_cast<u8>(Gpr32::Esp)) {
                        u8 src32 = 0;
                        if (src.kind == OperandKind::Reg &&
                            union_is_gpr32(src, &src32) &&
                            src32 == static_cast<u8>(Gpr32::Ebp)) {
                            result.is_mov_esp_ebp = true;
                            result.structure = StructuralKind::RestoreStack;
                            result.role = InsnRole::Structural;
                            break;
                        }
                        return fail_parse(kDiagCodeEspUnsupported,
                                          "mov esp,<non-ebp> is dynamic ESP "
                                          "outside the unified table");
                    }
                    if (dst32 == static_cast<u8>(Gpr32::Ebp)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "EBP cannot be a value-register "
                                          "destination");
                    }
                    if (src.kind == OperandKind::Reg) {
                        u8 src32 = 0;
                        if (!union_is_gpr32(src, &src32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r32,r32 requires a 32-bit "
                                              "GPR source");
                        }
                        if (src32 == static_cast<u8>(Gpr32::Esp)) {
                            union_add_effect(result, dst32, 32, 0, false, true);
                            result.is_mov_reg_esp = true;
                        } else if (src32 == static_cast<u8>(Gpr32::Ebp)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r32,ebp is not accepted in "
                                              "the unified table");
                        } else {
                            union_add_effect(result, src32, 32, 0, true, false);
                            union_add_effect(result, dst32, 32, 0, false, true);
                        }
                        direct();
                        break;
                    }
                    if (src.kind == OperandKind::Imm) {
                        if (!union_immediate_matches(src, 32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r32,imm requires an 8/32 "
                                              "bit immediate");
                        }
                        union_add_effect(result, dst32, 32, 0, false, true);
                        direct();
                        break;
                    }
                    if (src.kind == OperandKind::Mem) {
                        if (!handle_memory_source(src, 32)) {
                            return false;
                        }
                        union_add_effect(result, dst32, 32, 0, false, true);
                        direct();
                        break;
                    }
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "mov r32 source is outside the unified "
                                      "table");
                }
                if (dst.reg.cls == RegClass::Gpr8 && dst.width_bits == 8) {
                    u8 dst_parent = 0;
                    u8 dst_offset = 0;
                    if (!union_is_gpr8(dst, &dst_parent, &dst_offset)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov r8 destination is outside the "
                                          "unified table");
                    }
                    if (src.kind == OperandKind::Reg) {
                        u8 src_parent = 0;
                        u8 src_offset = 0;
                        if (!union_is_gpr8(src, &src_parent, &src_offset)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r8,r8 requires an 8-bit "
                                              "GPR source");
                        }
                        union_add_effect(result, src_parent, 8, src_offset, true,
                                         false);
                        union_add_effect(result, dst_parent, 8, dst_offset,
                                         false, true);
                        direct();
                        break;
                    }
                    if (src.kind == OperandKind::Imm) {
                        if (!union_immediate_matches(src, 8)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r8,imm requires an 8-bit "
                                              "immediate");
                        }
                        union_add_effect(result, dst_parent, 8, dst_offset,
                                         false, true);
                        direct();
                        break;
                    }
                    if (src.kind == OperandKind::Mem) {
                        if (!handle_memory_source(src, 8)) {
                            return false;
                        }
                        union_add_effect(result, dst_parent, 8, dst_offset,
                                         false, true);
                        direct();
                        break;
                    }
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "mov r8 source is outside the unified "
                                      "table");
                }
                if (dst.reg.cls == RegClass::Gpr32 && dst.width_bits == 32 &&
                    dst.reg.index == static_cast<u8>(Gpr32::Esp)) {
                    return fail_parse(kDiagCodeEspUnsupported,
                                      "unsupported ESP destination");
                }
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mov register destination is outside the "
                                  "unified table");
            }
            if (dst.kind == OperandKind::Mem) {
                const u8 width = dst.width_bits;
                if (width != 8 && width != 32) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "memory stores are 8-bit or 32-bit");
                }
                ValidatedMemAccess mem;
                if (!classify_union_memory(dst, width, false, true, &mem, code,
                                           reason)) {
                    return false;
                }
                if (src.kind == OperandKind::Reg) {
                    if (width == 32) {
                        u8 src32 = 0;
                        if (!union_is_gpr32(src, &src32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov [mem],r32 requires a 32-bit "
                                              "GPR source");
                        }
                        if (src32 == static_cast<u8>(Gpr32::Esp)) {
                            if (mem.kind != ValidatedMemKind::StackArg &&
                                mem.kind != ValidatedMemKind::StackLocal &&
                                mem.kind != ValidatedMemKind::FrameOther &&
                                mem.kind != ValidatedMemKind::FrameIndexed) {
                                return fail_parse(
                                    kDiagCodeFormUnsupported,
                                    "mov [mem],esp is only accepted for an "
                                    "EBP-relative structural ESP capture");
                            }
                            result.is_mov_mem_ebp_esp = true;
                            result.mem = mem;
                            // R2 S2a review M2: an indexed ESP capture still
                            // reads its index/base address registers; those
                            // effects must enter regs/live-in/definedness.
                            union_add_mem_address_reads(result, mem);
                            direct();
                            break;
                        }
                        if (src32 == static_cast<u8>(Gpr32::Ebp)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov [mem],ebp is not accepted");
                        }
                        union_add_effect(result, src32, 32, 0, true, false);
                        result.mem = mem;
                        union_add_mem_address_reads(result, mem);
                        direct();
                        break;
                    }
                    u8 src_parent = 0;
                    u8 src_offset = 0;
                    if (!union_is_gpr8(src, &src_parent, &src_offset)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov [mem],r8 requires an 8-bit GPR "
                                          "source");
                    }
                    union_add_effect(result, src_parent, 8, src_offset, true,
                                     false);
                    result.mem = mem;
                    union_add_mem_address_reads(result, mem);
                    direct();
                    break;
                }
                if (src.kind == OperandKind::Imm) {
                    if (!union_immediate_matches(src, width)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov [mem],imm width does not match "
                                          "the memory operand");
                    }
                    result.mem = mem;
                    union_add_mem_address_reads(result, mem);
                    direct();
                    break;
                }
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mov [mem] source is outside the unified "
                                  "table");
            }
            return fail_parse(kDiagCodeFormUnsupported,
                              "mov form is outside the unified table");
        }
        case Op::Lea: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "lea requires exactly two operands");
            }
            u8 dst32 = 0;
            if (union_is_gpr32(insn.operands[0], &dst32) &&
                dst32 == static_cast<u8>(Gpr32::Esp) &&
                insn.operands[1].kind == OperandKind::Mem &&
                insn.operands[1].width_bits == 32) {
                const MemOperand& address = insn.operands[1].mem;
                if (address.address_width_bits == 32 && address.has_base &&
                    address.base.cls == RegClass::Gpr32 &&
                    address.base.index ==
                        static_cast<u8>(Gpr32::Esp) &&
                    !address.has_index &&
                    (!address.has_disp || address.disp == 0)) {
                    // Stack-alignment hint emitted by the compiler: ESP is the
                    // same value before and after, so this is a true no-op.
                    result.is_lea_esp_noop = true;
                    direct();
                    break;
                }
            }
            if (!union_is_value_gpr32(insn.operands[0], &dst32)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "lea destination must be a non-frame 32-bit "
                                  "GPR");
            }
            if (insn.operands[1].kind != OperandKind::Mem ||
                insn.operands[1].width_bits != 32) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "lea source must be a 32-bit memory-address "
                                  "operand");
            }
            ValidatedMemAccess mem;
            const MemOperand& address = insn.operands[1].mem;
            if (!address.has_base && address.has_index) {
                // LEA-only base-less indexed address form: index*scale+disp.
                // This stays local to LEA: classify_union_memory continues to
                // reject absolute+index memory reads/writes globally.
                if (address.address_width_bits != 32) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "memory address width must be 32 bits");
                }
                if (address.index.cls != RegClass::Gpr32 ||
                    address.index.index >= 8) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "memory index must be a 32-bit GPR");
                }
                if (union_is_esp(address.index) ||
                    union_is_ebp(address.index)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "ESP/EBP cannot be a memory index");
                }
                if (address.scale != 1 && address.scale != 2 &&
                    address.scale != 4 && address.scale != 8) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "memory index scale must be 1/2/4/8");
                }
                const std::int64_t raw_disp =
                    address.has_disp ? address.disp : 0;
                if (raw_disp < static_cast<std::int64_t>(
                                   std::numeric_limits<std::int32_t>::min()) ||
                    raw_disp > static_cast<std::int64_t>(
                                   std::numeric_limits<std::int32_t>::max())) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "memory displacement is outside the "
                                      "signed 32-bit range");
                }
                mem.kind = ValidatedMemKind::General;
                mem.width_bits = 32;
                mem.has_base = false;
                mem.has_index = true;
                mem.index = static_cast<Gpr32>(address.index.index);
                mem.scale = address.scale;
                mem.disp = static_cast<std::int32_t>(raw_disp);
                mem.read = false;
                mem.write = false;
            } else if (!classify_union_memory(insn.operands[1], 32, false, false,
                                              &mem, code, reason)) {
                return false;
            }
            mem.is_lea_address = true;
            result.is_lea = true;
            result.lea_dst = static_cast<Gpr32>(dst32);
            result.mem = mem;
            union_add_mem_address_reads(result, mem);
            union_add_effect(result, dst32, 32, 0, false, true);
            direct();
            break;
        }
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "binary value forms require two operands");
            }
            if (insn.operand_size_override) {
                if (!is_16bit_test) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "the only accepted operand-size override "
                                      "is 16-bit test r16,r16");
                }
                const u8 dst16 = insn.operands[0].reg.index;
                const u8 src16 = insn.operands[1].reg.index;
                union_add_effect(result, dst16, 16, 0, true, false);
                union_add_effect(result, src16, 16, 0, true, false);
                result.flags.written = kUnionTrackedFlags;
                result.is_16bit_test = true;
                direct();
                break;
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if ((insn.op == Op::Add || insn.op == Op::Sub) &&
                dst.kind == OperandKind::Reg) {
                u8 idx = 0;
                if (union_is_gpr32(dst, &idx) &&
                    idx == static_cast<u8>(Gpr32::Esp)) {
                    if (!union_immediate_matches(src, 32)) {
                        return fail_parse(kDiagCodeEspUnsupported,
                                          "add/sub esp with a non-immediate "
                                          "source is outside the unified "
                                          "table");
                    }
                    result.role = InsnRole::Structural;
                    if (insn.op == Op::Add) {
                        result.is_add_esp_imm = true;
                        result.structure = StructuralKind::AddEspImm;
                    } else {
                        result.is_sub_esp_imm = true;
                        result.structure = StructuralKind::SubEspImm;
                    }
                    result.flags.undefined = kUnionTrackedFlags;
                    break;
                }
            }
            const bool compare_only =
                insn.op == Op::Cmp || insn.op == Op::Test;
            const bool zeroing =
                !compare_only &&
                detail::is_zeroing_idiom(insn, dst, src);
            u8 width = 0;
            bool dst_is_reg = false;
            u8 dst_parent = 0;
            u8 dst_offset = 0;
            u8 dst32 = 0;
            if (dst.kind == OperandKind::Reg) {
                if (union_is_value_gpr32(dst, &dst32)) {
                    width = 32;
                    dst_is_reg = true;
                    dst_parent = dst32;
                    dst_offset = 0;
                } else if (dst.reg.cls == RegClass::Gpr8 &&
                           dst.width_bits == 8) {
                    if (insn.op != Op::Cmp && insn.op != Op::Test) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "8-bit ALU forms are limited to "
                                          "cmp/test in the unified table");
                    }
                    width = 8;
                    dst_is_reg = true;
                    if (!union_is_gpr8(dst, &dst_parent, &dst_offset)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "binary r8 destination is outside the "
                                          "unified table");
                    }
                } else if (dst.reg.cls == RegClass::Gpr32 &&
                           dst.width_bits == 32 &&
                           dst.reg.index == static_cast<u8>(Gpr32::Esp)) {
                    return fail_parse(kDiagCodeEspUnsupported,
                                      "unsupported ESP binary destination");
                } else {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "binary destination is outside the "
                                      "unified table");
                }
            } else if (dst.kind == OperandKind::Mem) {
                width = dst.width_bits;
                if (width != 8 && width != 32) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "binary memory destination is 8-bit or "
                                      "32-bit");
                }
                ValidatedMemAccess mem;
                if (!classify_union_memory(dst, width, true, !compare_only,
                                           &mem, code, reason)) {
                    return false;
                }
                result.mem = mem;
                union_add_mem_address_reads(result, mem);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "binary destination is outside the unified "
                                  "table");
            }

            const bool constant_result =
                dst_is_reg && width == 32 &&
                src.kind == OperandKind::Imm && !src.imm_relative &&
                src.width_bits == 32 &&
                ((insn.op == Op::Or &&
                  static_cast<u32>(src.imm) == 0xFFFFFFFFu) ||
                 (insn.op == Op::And && static_cast<u32>(src.imm) == 0u));

            if (dst_is_reg) {
                if (compare_only || (!zeroing && !constant_result)) {
                    union_add_effect(result, dst_parent, width, dst_offset, true,
                                     false);
                }
            }

            if (src.kind == OperandKind::Reg) {
                if (width == 32) {
                    u8 src32 = 0;
                    if (!union_is_gpr32(src, &src32)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "binary r32 source must be a 32-bit "
                                          "GPR");
                    }
                    if (src32 == static_cast<u8>(Gpr32::Esp)) {
                        return fail_parse(kDiagCodeEspUnsupported,
                                          "ESP is not a binary value source");
                    }
                    if (src32 == static_cast<u8>(Gpr32::Ebp)) {
                        if (insn.op != Op::Xor || !dst_is_reg) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "EBP is only accepted as the "
                                              "GS-cookie xor source");
                        }
                        result.is_xor_ebp = true;
                        result.xor_ebp_reg = static_cast<Gpr32>(dst32);
                    } else if (!zeroing) {
                        union_add_effect(result, src32, 32, 0, true, false);
                    }
                } else {
                    u8 src_parent = 0;
                    u8 src_offset = 0;
                    if (!union_is_gpr8(src, &src_parent, &src_offset)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "binary r8 source must be an 8-bit "
                                          "GPR");
                    }
                    if (!zeroing) {
                        union_add_effect(result, src_parent, 8, src_offset, true,
                                         false);
                    }
                }
            } else if (src.kind == OperandKind::Imm) {
                if (!union_immediate_matches(src, width)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "binary immediate width does not match "
                                      "the destination");
                }
            } else if (src.kind == OperandKind::Mem) {
                const u8 before_count = static_cast<u8>(result.regs.size());
                (void)before_count;
                if (!handle_memory_source(src, width)) {
                    return false;
                }
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "binary source is outside the unified "
                                  "table");
            }

            if (dst_is_reg && !compare_only) {
                union_add_effect(result, dst_parent, width, dst_offset, false,
                                 true);
            }
            result.flags.written = kUnionTrackedFlags;
            direct();
            break;
        }
        case Op::Sbb: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "sbb requires exactly two operands");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst32 = 0;
            if (!union_is_value_gpr32(dst, &dst32)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "sbb destination must be a non-frame 32-bit "
                                  "GPR");
            }
            union_add_effect(result, dst32, 32, 0, true, true);
            if (src.kind == OperandKind::Reg) {
                u8 src32 = 0;
                if (!union_is_value_gpr32(src, &src32)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "sbb source must be a non-frame 32-bit "
                                      "GPR");
                }
                union_add_effect(result, src32, 32, 0, true, false);
            } else if (src.kind == OperandKind::Imm) {
                if (!union_immediate_matches(src, 32)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "sbb immediate must be an 8/32-bit "
                                      "immediate");
                }
            } else if (src.kind == OperandKind::Mem) {
                if (!handle_memory_source(src, 32)) {
                    return false;
                }
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "sbb source is outside the unified table");
            }
            result.flags.read = kFlagCf;
            result.flags.written = kUnionTrackedFlags;
            direct();
            break;
        }
        case Op::Cdq: {
            if (insn.operand_count != 0) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "cdq requires no explicit operands");
            }
            // cdq sign-extends EAX into EDX; it does not touch flags.
            union_add_effect(result, static_cast<u8>(Gpr32::Eax), 32, 0, true,
                             false);
            union_add_effect(result, static_cast<u8>(Gpr32::Edx), 32, 0, false,
                             true);
            direct();
            break;
        }
        case Op::Idv: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "idiv requires exactly one operand");
            }
            u8 src = 0;
            if (!union_is_value_gpr32(insn.operands[0], &src)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "idiv source must be a non-frame 32-bit GPR "
                                  "(memory, 8/16-bit and imul forms are outside "
                                  "the unified table)");
            }
            // EDX:EAX / src: reads happen before the two writes. EAX and EDX
            // are always read (EDX must not become a spurious entry live-in),
            // and the divisor is read only when it is not already EAX/EDX.
            union_add_effect(result, static_cast<u8>(Gpr32::Eax), 32, 0, true,
                             false);
            union_add_effect(result, static_cast<u8>(Gpr32::Edx), 32, 0, true,
                             false);
            if (src != static_cast<u8>(Gpr32::Eax) &&
                src != static_cast<u8>(Gpr32::Edx)) {
                union_add_effect(result, src, 32, 0, true, false);
            }
            union_add_effect(result, static_cast<u8>(Gpr32::Eax), 32, 0, false,
                             true);
            union_add_effect(result, static_cast<u8>(Gpr32::Edx), 32, 0, false,
                             true);
            // All arithmetic flags are undefined after a divide; #DE
            // (divide-by-zero/overflow) is not modeled.
            result.flags.undefined = kArithmeticFlags;
            direct();
            break;
        }
        case Op::Mul: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mul requires exactly one operand");
            }
            u8 src = 0;
            if (!union_is_value_gpr32(insn.operands[0], &src)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mul source must be a non-frame 32-bit GPR "
                                  "(memory, 16-bit and imul forms are outside "
                                  "the unified table)");
            }
            // EDX:EAX = EAX * src: reads happen before the two writes.
            union_add_effect(result, static_cast<u8>(Gpr32::Eax), 32, 0, true,
                             false);
            if (src != static_cast<u8>(Gpr32::Eax)) {
                union_add_effect(result, src, 32, 0, true, false);
            }
            union_add_effect(result, static_cast<u8>(Gpr32::Eax), 32, 0, false,
                             true);
            union_add_effect(result, static_cast<u8>(Gpr32::Edx), 32, 0, false,
                             true);
            // CF/OF are architecturally defined; PF/AF/ZF/SF are undefined.
            result.flags.written = kFlagCf | kFlagOf;
            result.flags.undefined = kFlagPf | kFlagAf | kFlagZf | kFlagSf;
            direct();
            break;
        }
        case Op::Setcc: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "setcc requires exactly one operand");
            }
            u8 parent = 0;
            u8 offset = 0;
            if (!union_is_gpr8(insn.operands[0], &parent, &offset) ||
                offset != 0) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "setcc destination must be a low-byte 8-bit "
                                  "GPR (memory and high-byte forms are outside "
                                  "the unified table)");
            }
            bool supported = false;
            const FlagsMask read = union_condition_reads(insn.cond, &supported);
            if (!supported) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "setcc condition is not in the shared "
                                  "CF/ZF/SF/OF table");
            }
            result.flags.read = read;
            union_add_effect(result, parent, 8, offset, false, true);
            direct();
            break;
        }
        case Op::Neg: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "neg requires exactly one operand");
            }
            u8 idx = 0;
            if (!union_is_value_gpr32(insn.operands[0], &idx)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "neg requires a non-frame 32-bit GPR operand");
            }
            union_add_effect(result, idx, 32, 0, true, true);
            result.flags.written = kUnionTrackedFlags;
            direct();
            break;
        }
        case Op::Inc:
        case Op::Dec: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "inc/dec requires exactly one operand");
            }
            if (insn.operands[0].kind == OperandKind::Reg) {
                u8 idx = 0;
                if (!union_is_value_gpr32(insn.operands[0], &idx)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "inc/dec requires a non-frame 32-bit "
                                      "GPR");
                }
                union_add_effect(result, idx, 32, 0, true, true);
            } else if (insn.operands[0].kind == OperandKind::Mem) {
                ValidatedMemAccess mem;
                if (!classify_union_memory(insn.operands[0], 32, true, true,
                                           &mem, code, reason)) {
                    return false;
                }
                result.mem = mem;
                union_add_mem_address_reads(result, mem);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "inc/dec requires a non-frame 32-bit GPR or "
                                  "a 32-bit memory operand");
            }
            result.flags.written = kFlagZf | kFlagSf | kFlagOf;
            direct();
            break;
        }
        case Op::Sar:
        case Op::Shr:
        case Op::Shl: {
            if (insn.operand_count != 2 ||
                !union_is_value_gpr32(insn.operands[0])) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "shift requires a non-frame 32-bit GPR "
                                  "destination and an imm8 count");
            }
            const Operand& count = insn.operands[1];
            if (count.kind != OperandKind::Imm || count.imm_relative ||
                count.imm_width_bits != 8) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "shift count must be an 8-bit immediate");
            }
            u8 idx = 0;
            union_is_value_gpr32(insn.operands[0], &idx);
            union_add_effect(result, idx, 32, 0, true, true);
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            if (masked != 0) {
                result.flags.written = kFlagCf | kFlagZf;
                result.flags.undefined = kFlagSf | kFlagOf;
            }
            direct();
            break;
        }
        case Op::Rol: {
            if (insn.operand_count != 2 ||
                !union_is_value_gpr32(insn.operands[0])) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "rol requires a non-frame 32-bit GPR "
                                  "destination and an imm8 count");
            }
            const Operand& count = insn.operands[1];
            if (count.kind != OperandKind::Imm || count.imm_relative ||
                count.imm_width_bits != 8) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "rol count must be an 8-bit immediate");
            }
            u8 idx = 0;
            union_is_value_gpr32(insn.operands[0], &idx);
            union_add_effect(result, idx, 32, 0, true, true);
            // 32-bit rotate counts are masked to 5 bits. CF is defined for any
            // nonzero count; OF is defined only for count 1 and undefined for
            // larger counts. A zero masked count leaves every flag unchanged.
            // ROL never reads CF and does not touch PF/AF/ZF/SF.
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            if (masked != 0) {
                result.flags.written = kFlagCf;
                if (masked == 1) {
                    result.flags.written |= kFlagOf;
                } else {
                    result.flags.undefined = kFlagOf;
                }
            }
            direct();
            break;
        }
        case Op::Jmp: {
            if (union_direct_branch_form(insn)) {
                direct();
                break;
            }
            if (insn.op == Op::Jmp && insn.branch == BranchKind::IndirectReg &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Reg) {
                u8 reg = 0;
                if (union_is_value_gpr32(insn.operands[0], &reg)) {
                    // Indirect register tail jump (virtual dispatch). The
                    // analyzer treats it as a terminal tail return; Action
                    // lowering rejects it until a dynamic tail-call form exists.
                    union_add_effect(result, reg, 32, 0, true, false);
                    result.is_indirect_tail_jmp = true;
                    direct();
                    break;
                }
            }
            return fail_parse(kDiagCodeFormUnsupported,
                              "only a direct near jmp or an indirect-register "
                              "tail jmp is accepted; other indirect jmp forms "
                              "are outside the table");
        }
        case Op::Jcc: {
            if (!union_direct_branch_form(insn)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only a direct in-function jcc is accepted");
            }
            bool supported = false;
            const FlagsMask read = union_condition_reads(insn.cond, &supported);
            if (!supported) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "conditional branch condition is not in the "
                                  "shared CF/ZF/SF/OF table");
            }
            result.flags.read = read;
            direct();
            break;
        }
        case Op::Call: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "call requires exactly one operand");
            }
            const Operand& target = insn.operands[0];
            result.is_call = true;
            if (insn.branch == BranchKind::Direct) {
                if (!union_direct_branch_form(insn)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "only a direct rel32 call target is "
                                      "accepted as a direct call");
                }
                result.call_kind = CallTargetKind::Direct;
                result.call_target_ea = insn.branch_target.value_or(0);
            } else if (insn.branch == BranchKind::IndirectReg) {
                u8 index = 0;
                if (!union_is_gpr32(target, &index)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "register call target must be a 32-bit "
                                      "GPR");
                }
                result.call_kind = CallTargetKind::Register;
                result.call_target_reg = static_cast<Gpr32>(index);
                union_add_effect(result, index, 32, 0, true, false);
            } else if (insn.branch == BranchKind::IndirectMem) {
                ValidatedMemAccess mem;
                if (!classify_union_memory(target, 32, true, false, &mem, code,
                                           reason)) {
                    return false;
                }
                mem.read = false;
                mem.write = false;
                mem.is_call_target = true;
                result.call_kind = CallTargetKind::Memory;
                result.call_target_mem = mem;
                union_add_mem_address_reads(result, mem);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only near direct/register/memory calls are "
                                  "in the unified table");
            }
            result.flags.undefined = kUnionTrackedFlags;
            result.role = InsnRole::Structural;
            result.structure = StructuralKind::None;
            break;
        }
        case Op::Ret: {
            result.role = InsnRole::Structural;
            if (insn.operand_count == 0) {
                result.structure = StructuralKind::Ret;
                break;
            }
            if (insn.operand_count == 1) {
                const Operand& imm = insn.operands[0];
                if (imm.kind != OperandKind::Imm || imm.width_bits != 16 ||
                    imm.imm_width_bits != 16 || imm.imm_relative) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "only ret and ret imm16 are accepted");
                }
                result.structure = StructuralKind::RetImm;
                break;
            }
            return fail_parse(kDiagCodeFormUnsupported,
                              "only ret and ret imm16 are accepted");
        }
        case Op::Stosd: {
            if (insn.operand_count != 0) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "stosd requires no explicit operands");
            }
            if (insn.rep != 0xF3) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only rep stosd (F3 AB) is accepted");
            }
            // REP STOSD reads EAX as the stored value, reads/writes ECX and
            // EDI, and stores EAX to [EDI]. Like the other store forms, the
            // source EAX read is part of the effects (so an undefined EAX
            // becomes entry live-in / a missing-read fact).
            // WORKAROUND: the repeat count and the DF direction are not
            // modeled (the flag model tracks only CF/ZF/SF/OF), so this is a
            // single synthetic 32-bit [EDI] write assuming DF=0. P1 keeps the
            // node Opaque and P6 fails closed; no typed lowering is claimed.
            union_add_effect(result, static_cast<u8>(Gpr32::Eax), 32, 0, true,
                             false);
            union_add_effect(result, static_cast<u8>(Gpr32::Ecx), 32, 0, true,
                             false);
            union_add_effect(result, static_cast<u8>(Gpr32::Edi), 32, 0, true,
                             false);
            union_add_effect(result, static_cast<u8>(Gpr32::Ecx), 32, 0, false,
                             true);
            union_add_effect(result, static_cast<u8>(Gpr32::Edi), 32, 0, false,
                             true);
            ValidatedMemAccess mem;
            mem.kind = ValidatedMemKind::General;
            mem.width_bits = 32;
            mem.has_base = true;
            mem.base = Gpr32::Edi;
            mem.has_index = false;
            mem.scale = 1;
            mem.disp = 0;
            mem.write = true;
            mem.read = false;
            result.mem = mem;
            direct();
            break;
        }
        case Op::Unclassified:
            return fail_parse(kDiagCodeOpUnclassified,
                              "decoded instruction is not in the normalized op "
                              "table");
        case Op::Leave: {
            if (insn.operand_count != 0) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "leave requires no explicit operands");
            }
            result.role = InsnRole::Structural;
            result.structure = StructuralKind::Leave;
            break;
        }
        default:
            return fail_parse(kDiagCodeFormUnsupported,
                              "instruction form is outside the unified table");
    }
    *out = std::move(result);
    return true;
}

ClassifyResult classify_union_callback(const DecodedInsn& insn,
                                       std::string module,
                                       std::optional<guest_ea> fn_ea) {
    ClassifyResult result;
    InsnEffects effects;
    const char* code = kDiagCodeFormUnsupported;
    std::string reason;
    if (!classify_union_instruction_impl(insn, &effects, &code, &reason)) {
        result.diagnostic =
            make_union_insn_diag(insn, code, "gen_instruction",
                                 std::move(reason), fn_ea, std::move(module));
        return result;
    }
    if (fn_ea.has_value() && insn.ea == *fn_ea &&
        union_is_hotpatch_entry_nop_form(insn)) {
        effects.regs.clear();
        effects.role = InsnRole::Direct;
        effects.structure = StructuralKind::None;
        effects.is_hotpatch_nop = true;
    }
    InsnFacts facts;
    facts.role = effects.role;
    facts.structure = effects.structure;
    facts.flags = effects.flags;
    result.facts = facts;
    result.effects = std::move(effects);
    return result;
}

// ---------------------------------------------------------------------------
// R2 S2a structure pass (standard EBP, EH, F2a frameless no-stack leaf and the
// restricted frameless frame) and one dataflow.
// ---------------------------------------------------------------------------

enum class UnifiedPushRole : u8 { None, Registration, Save, Temp, Body };
enum class UnifiedFrameKind : u8 {
    StandardEbp,
    EhFrame,
    FramelessNoStack,
    // Restricted frameless frame: no EBP frame, but callee-saved entry/body
    // saves, call setup/cleanup, general LEA and general 8/32-bit memory reads
    // are accepted. Still no EBP/ESP value or memory use, sub esp, fs:[0],
    // leave or prologue/epilogue frame operations.
    Frameless,
};

struct UnifiedPrologueSaved {
    Gpr32 reg = Gpr32::Ebx;
    guest_ea save_ea = 0;
};

struct FunctionStructure {
    UnifiedFrameKind frame_kind = UnifiedFrameKind::StandardEbp;
    // F2a sentinel: false for the frameless no-stack leaf and the restricted
    // frameless frame, so instruction 0 is never treated as a prologue
    // prefix/seed. Standard EBP and EH set true.
    bool has_prologue = true;
    std::size_t prologue_last_index = 1;
    // Index of the entry `push ebp` (0 normally, 1 after the function-entry
    // MSVC hotpatch nop prefix).
    std::size_t entry_push_index = 0;
    std::vector<UnifiedPushRole> push_roles;
    std::vector<UnifiedPrologueSaved> saved;
    bool has_eh_frame_prologue = false;
    EhFramePrologueFacts eh_prologue;
    // Body `mov fs:[0],r` instructions accepted as the EH node-restore
    // epilogue pair (immediately preceded in the same block by the node-slot
    // load); all other body fs:[0] accesses fail closed.
    std::vector<u8> body_eh_epilogue_fs0;
    std::vector<CallSiteFact> call_sites;
};

bool unified_single_write_reg(const InsnEffects& eff, u8* reg) {
    bool found = false;
    u8 value = 0;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.write) {
            if (found) {
                return false;
            }
            found = true;
            value = static_cast<u8>(effect.gpr);
        }
    }
    if (found && reg != nullptr) {
        *reg = value;
    }
    return found;
}

bool unified_single_read_reg(const InsnEffects& eff, u8* reg) {
    bool found = false;
    u8 value = 0;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.read) {
            if (found) {
                return false;
            }
            found = true;
            value = static_cast<u8>(effect.gpr);
        }
    }
    if (found && reg != nullptr) {
        *reg = value;
    }
    return found;
}

// Exact 32-bit ECX setup shapes allowed immediately before a Direct call when
// call-argument pushes precede the setup:
//   - `mov ecx, r32`      (source is a 32-bit value GPR, ESP/EBP excluded);
//   - `mov ecx, [mem32]`  (validated 32-bit memory read, not RMW; absolute,
//                          stack-local/argument, general and base/index
//                          addresses are accepted);
//   - `lea ecx, [mem]`    (validated address formation, no memory access).
// Segment overrides / fs:[0] are excluded. The instruction must write only
// ECX as a full 32-bit GPR (offset 0), read only 32-bit value GPRs (base/index
// reads allowed), and not touch flags. Partial-width, immediate-source and
// other-register writes do not match. The setup instruction itself stays an
// ordinary Direct node.
bool unified_is_ecx_setup(const DecodedInsn& insn, const InsnEffects& eff) {
    if ((insn.op != Op::Mov && insn.op != Op::Lea) ||
        insn.operand_count != 2 || eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None || eff.is_fs0 ||
        eff.flags.read != 0 || eff.flags.written != 0 ||
        eff.flags.undefined != 0) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) ||
        dst != static_cast<u8>(Gpr32::Ecx)) {
        return false;
    }
    if (insn.op == Op::Lea) {
        if (!eff.is_lea || !eff.mem.has_value() ||
            insn.operands[1].kind != OperandKind::Mem ||
            eff.lea_dst != Gpr32::Ecx) {
            return false;
        }
        const ValidatedMemAccess& mem = *eff.mem;
        if (!mem.is_lea_address || mem.read || mem.write ||
            mem.width_bits != 32 || mem.segment != SegOverride::None ||
            mem.is_call_target) {
            return false;
        }
    } else if (eff.mem.has_value()) {
        if (eff.is_lea || insn.operands[1].kind != OperandKind::Mem) {
            return false;
        }
        const ValidatedMemAccess& mem = *eff.mem;
        if (mem.width_bits != 32 || !mem.read || mem.write ||
            mem.is_lea_address || mem.segment != SegOverride::None ||
            mem.is_call_target) {
            return false;
        }
    } else {
        if (eff.is_lea) {
            return false;
        }
        u8 src = 0;
        if (!union_is_value_gpr32(insn.operands[1], &src) ||
            eff.regs.size() != 2) {
            return false;
        }
        bool read_source = false;
        for (const ValidatedRegEffect& effect : eff.regs) {
            if (effect.width_bits == 32 && effect.byte_offset == 0 &&
                effect.read && !effect.write &&
                static_cast<u8>(effect.gpr) == src) {
                read_source = true;
            }
        }
        if (!read_source) {
            return false;
        }
    }
    bool wrote_ecx = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.width_bits != 32 || effect.byte_offset != 0) {
            return false;
        }
        if (effect.write) {
            if (effect.read || static_cast<u8>(effect.gpr) != dst ||
                wrote_ecx) {
                return false;
            }
            wrote_ecx = true;
            continue;
        }
        if (!effect.read || effect.gpr == Gpr32::Esp ||
            effect.gpr == Gpr32::Ebp) {
            return false;
        }
    }
    return wrote_ecx;
}

// Exact register-call target setup shapes allowed immediately before a
// Register call when call-argument pushes precede the setup:
//   - `mov reg, imm32`           (32-bit immediate, no flags, no memory);
//   - `mov reg, dword ptr [abs]` (32-bit absolute memory read, no base/index,
//                                  not LEA, no segment override/RMW).
// The instruction must write only the call's target register as a full 32-bit
// GPR and read/write no other register or flags. The setup itself stays an
// ordinary Direct node.
bool unified_is_register_call_target_setup(const DecodedInsn& insn,
                                           const InsnEffects& eff,
                                           u8 target_reg) {
    if (insn.op != Op::Mov || insn.operand_count != 2 ||
        eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None || eff.is_lea || eff.is_fs0 ||
        eff.is_push || eff.is_pop || eff.is_call || eff.flags.read != 0 ||
        eff.flags.written != 0 || eff.flags.undefined != 0) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) || dst != target_reg) {
        return false;
    }
    const Operand& src = insn.operands[1];
    if (eff.mem.has_value()) {
        const ValidatedMemAccess& mem = *eff.mem;
        if (src.kind != OperandKind::Mem ||
            mem.kind != ValidatedMemKind::Absolute || mem.width_bits != 32 ||
            !mem.read || mem.write || mem.has_base || mem.has_index ||
            mem.segment != SegOverride::None || mem.is_lea_address ||
            mem.is_call_target) {
            return false;
        }
    } else {
        if (src.kind != OperandKind::Imm ||
            !union_immediate_matches(src, 32)) {
            return false;
        }
    }
    bool wrote = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.width_bits != 32 || effect.byte_offset != 0 ||
            !effect.write || effect.read ||
            static_cast<u8>(effect.gpr) != dst || wrote) {
            return false;
        }
        wrote = true;
    }
    return wrote;
}

// Total number of pure argument value-computation instructions the call
// cluster scan may step across before it stops and leaves earlier pushes
// uncollected.
constexpr u32 kMaxCallArgValueComputations = 8;

// `insn` is a pure argument value-computation for `target_reg` when it is an
// ordinary Direct node that writes exactly one full 32-bit GPR (`target_reg`)
// and reads only values that are already available (no ESP/frame/fs:[0], no
// memory write/RMW, no indexed/segment/call-target memory). The per-op
// whitelist matches the current P1 value-node capabilities: LEA address
// formation, MOV imm32/GPR32/validated 32-bit memory read, and 32-bit register
// ADD/SUB/AND/OR/XOR/SBB/INC/SAR/SHR. Flags may be read/written because the
// computation is never removed and keeps its own liveness/validation node.
bool unified_is_call_arg_value_computation(const DecodedInsn& insn,
                                           const InsnEffects& eff,
                                           u8 target_reg) {
    if (eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None) {
        return false;
    }
    switch (insn.op) {
        case Op::Lea:
        case Op::Mov:
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Sbb:
        case Op::Inc:
        case Op::Sar:
        case Op::Shr:
            break;
        default:
            return false;
    }
    if (eff.is_push || eff.is_pop || eff.is_call || eff.is_fs0 ||
        eff.is_mov_ebp_esp || eff.is_mov_esp_ebp || eff.is_sub_esp_imm ||
        eff.is_add_esp_imm || eff.is_mov_mem_ebp_esp || eff.is_xor_ebp ||
        eff.is_mov_reg_esp || eff.is_indirect_tail_jmp ||
        eff.is_lea_esp_noop || eff.is_hotpatch_nop || eff.is_16bit_test) {
        return false;
    }
    if (eff.is_lea != (insn.op == Op::Lea)) {
        return false;
    }
    if (eff.mem.has_value()) {
        const ValidatedMemAccess& mem = *eff.mem;
        if (mem.width_bits != 32 || mem.segment != SegOverride::None ||
            mem.has_index || mem.kind == ValidatedMemKind::FrameIndexed ||
            mem.is_call_target) {
            return false;
        }
        if (mem.has_base && mem.base == Gpr32::Esp) {
            return false;
        }
        if (insn.op == Op::Lea) {
            if (!mem.is_lea_address || mem.read || mem.write) {
                return false;
            }
        } else if (!mem.read || mem.write) {
            return false;
        }
    } else if (insn.op == Op::Lea) {
        return false;
    }
    bool wrote = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.gpr == Gpr32::Esp || effect.gpr == Gpr32::Ebp) {
            return false;
        }
        if (!effect.write) {
            continue;
        }
        if (effect.width_bits != 32 || effect.byte_offset != 0 ||
            static_cast<u8>(effect.gpr) != target_reg || wrote) {
            return false;
        }
        wrote = true;
    }
    return wrote;
}

// ---------------------------------------------------------------------------
// WORKAROUND: narrow current-WinMain constant vtable-call recognition.
//
// The analyzer has no object/vtable/points-to model. For the current AGE
// WinMain only, these class/vtable/slot -> target relations were confirmed by
// hand:
//   - Arg object (returned by the direct constructor call 0x401AA0 and moved
//     from EAX): vtable 0x51D870 slot 0 -> 0x401C60 (scalar deleting
//     destructor, thiscall, one 4-byte stack slot, callee ret 4);
//   - Command object loaded from global [0x55E1BC]: vtable 0x51F52C slot 0 ->
//     0x414A90 (same deleting-destructor shape);
//   - Reg subobject at Command + 0xAA514: vtable 0x5297DC slot 1/3/4/5 ->
//     0x4904D0 / 0x492AB0 / 0x492B00 / 0x492BE0 (thiscall methods, callee
//     ret 4 / 8 / 8 / 8).
// This recognizer matches only these exact object-source shapes, the two
// confirmed vtable-register load shapes (`mov v,[obj]` and
// `mov v,[cmd+0xAA514]`), and the confirmed slot displacements. Any other
// indirect call, unknown vtable/slot, or unrecognized object source stays
// Register/Memory and fails closed downstream.
// ---------------------------------------------------------------------------

constexpr guest_ea kKnownArgCtorEa = 0x00401AA0u;
constexpr guest_ea kKnownCommandGlobalEa = 0x0055E1BCu;
constexpr u32 kKnownRegSubobjectDisp = 0x000AA514u;

enum class KnownVtableClass : u8 { Arg, Command, Reg };

enum class KnownObjectKind : u8 { Arg, Command, Reg };

struct KnownObjectProof {
    bool ok = false;
    bool concrete = false;
};

bool unified_insn_writes_gpr(const InsnEffects& eff, u8 gpr) {
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.write && static_cast<u8>(effect.gpr) == gpr) {
            return true;
        }
    }
    if (eff.is_pop && static_cast<u8>(eff.pop_reg_index) == gpr) {
        return true;
    }
    if (eff.is_call && !union_is_callee_saved(gpr)) {
        return true;
    }
    return false;
}

bool unified_is_gpr_zeroing(const DecodedInsn& insn) {
    if (insn.operand_count != 2) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst)) {
        return false;
    }
    if (insn.op == Op::Xor) {
        u8 src = 0;
        return union_is_gpr32(insn.operands[1], &src) && dst == src;
    }
    if (insn.op == Op::Mov && insn.operands[1].kind == OperandKind::Imm &&
        !insn.operands[1].imm_relative &&
        union_immediate_matches(insn.operands[1], 32)) {
        return static_cast<u32>(insn.operands[1].imm) == 0u;
    }
    return false;
}

bool unified_is_command_global_load(const DecodedInsn& insn,
                                    const InsnEffects& eff, u8 reg) {
    if (insn.op != Op::Mov || insn.operand_count != 2 || eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None || eff.is_lea || eff.is_fs0 ||
        eff.is_push || eff.is_pop || eff.is_call || insn.operands[1].kind != OperandKind::Mem ||
        !eff.mem.has_value()) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) || dst != reg) {
        return false;
    }
    const ValidatedMemAccess& mem = *eff.mem;
    if (mem.kind != ValidatedMemKind::Absolute || mem.width_bits != 32 ||
        !mem.read || mem.write || mem.has_base || mem.has_index ||
        mem.segment != SegOverride::None || mem.is_lea_address ||
        mem.is_call_target ||
        mem.disp != static_cast<std::int32_t>(kKnownCommandGlobalEa)) {
        return false;
    }
    bool wrote = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (!effect.write) {
            return false;
        }
        if (effect.width_bits != 32 || effect.byte_offset != 0 ||
            static_cast<u8>(effect.gpr) != reg || wrote) {
            return false;
        }
        wrote = true;
    }
    return wrote;
}

bool unified_is_reg_add_constant(const DecodedInsn& insn,
                                 const InsnEffects& eff, u8 reg, u32 imm) {
    if (insn.op != Op::Add || insn.operand_count != 2 ||
        eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None || eff.is_lea || eff.is_fs0 ||
        eff.is_push || eff.is_pop || eff.is_call || eff.mem.has_value()) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) || dst != reg) {
        return false;
    }
    const Operand& src = insn.operands[1];
    if (src.kind != OperandKind::Imm || src.imm_relative ||
        !union_immediate_matches(src, 32) ||
        static_cast<u32>(src.imm) != imm) {
        return false;
    }
    bool wrote = false;
    bool read = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.width_bits != 32 || effect.byte_offset != 0 ||
            static_cast<u8>(effect.gpr) != reg) {
            return false;
        }
        if (effect.write) {
            if (wrote || effect.read) {
                return false;
            }
            wrote = true;
        } else if (effect.read) {
            if (read) {
                return false;
            }
            read = true;
        } else {
            return false;
        }
    }
    return wrote && read;
}

bool unified_is_arg_ctor_return(const Cfg& cfg, const CfgBlock& block,
                                std::size_t local_pos, u8 reg) {
    if (local_pos == 0) {
        return false;
    }
    const CfgInsn& mov = cfg.insns[block.insn_indices[local_pos]];
    const InsnEffects& mov_eff = *mov.effects;
    if (mov.insn.op != Op::Mov || mov.insn.operand_count != 2 ||
        mov_eff.role != InsnRole::Direct ||
        mov_eff.structure != StructuralKind::None || mov_eff.mem.has_value() ||
        mov_eff.is_lea || mov_eff.is_fs0 || mov_eff.is_push || mov_eff.is_pop ||
        mov_eff.is_call) {
        return false;
    }
    u8 dst = 0;
    u8 src = 0;
    if (!union_is_gpr32(mov.insn.operands[0], &dst) || dst != reg ||
        !union_is_gpr32(mov.insn.operands[1], &src) ||
        src != static_cast<u8>(Gpr32::Eax)) {
        return false;
    }
    bool wrote = false;
    bool read_eax = false;
    for (const ValidatedRegEffect& effect : mov_eff.regs) {
        if (effect.width_bits != 32 || effect.byte_offset != 0) {
            return false;
        }
        if (effect.write) {
            if (effect.read || static_cast<u8>(effect.gpr) != reg || wrote) {
                return false;
            }
            wrote = true;
        } else if (effect.read) {
            if (static_cast<u8>(effect.gpr) != src || read_eax) {
                return false;
            }
            read_eax = true;
        } else {
            return false;
        }
    }
    if (!wrote || !read_eax) {
        return false;
    }
    const CfgInsn& prev = cfg.insns[block.insn_indices[local_pos - 1]];
    const InsnEffects& prev_eff = *prev.effects;
    return prev_eff.is_call && prev_eff.call_kind == CallTargetKind::Direct &&
           prev_eff.call_target_ea == kKnownArgCtorEa;
}

KnownObjectProof unified_prove_known_object(
    const Cfg& cfg, const FunctionStructure& structure,
    const std::vector<std::vector<std::size_t>>& predecessors,
    std::size_t block_index, std::size_t limit_pos, u8 reg,
    KnownObjectKind want, std::vector<u8>& visiting) {
    KnownObjectProof fail;
    if (block_index >= cfg.blocks.size() ||
        visiting[block_index] != 0) {
        return fail;
    }
    const CfgBlock& block = cfg.blocks[block_index];
    const std::size_t limit = std::min(limit_pos, block.insn_indices.size());
    for (std::size_t p = limit; p > 0; --p) {
        const std::size_t local = p - 1;
        const std::size_t insn_index = block.insn_indices[local];
        if (structure.has_prologue &&
            insn_index <= structure.prologue_last_index) {
            break;
        }
        const CfgInsn& ci = cfg.insns[insn_index];
        const InsnEffects& eff = *ci.effects;
        if (!unified_insn_writes_gpr(eff, reg)) {
            continue;
        }
        // The nearest write on this path determines the provenance. A zeroing
        // write is accepted as "null" (the WinMain null-checked object
        // register can be null on one path) but is not a concrete object.
        if (unified_is_gpr_zeroing(ci.insn)) {
            KnownObjectProof proof;
            proof.ok = true;
            return proof;
        }
        // A direct constructor return moved out of EAX is the only Arg object
        // source; check it before the generic register-copy rule.
        if (want == KnownObjectKind::Arg &&
            unified_is_arg_ctor_return(cfg, block, local, reg)) {
            KnownObjectProof proof;
            proof.ok = true;
            proof.concrete = true;
            return proof;
        }
        // mov reg, src_reg copies src_reg's provenance.
        if (ci.insn.op == Op::Mov && !eff.mem.has_value() && !eff.is_lea &&
            !eff.is_fs0 && !eff.is_push && !eff.is_pop && !eff.is_call) {
            u8 src = 0;
            u8 dst = 0;
            if (union_is_gpr32(ci.insn.operands[0], &dst) && dst == reg &&
                union_is_gpr32(ci.insn.operands[1], &src) &&
                src != static_cast<u8>(Gpr32::Esp) &&
                src != static_cast<u8>(Gpr32::Ebp)) {
                bool plain = true;
                for (const ValidatedRegEffect& effect : eff.regs) {
                    if (effect.width_bits != 32 || effect.byte_offset != 0) {
                        plain = false;
                        break;
                    }
                    if (effect.write) {
                        if (effect.read || static_cast<u8>(effect.gpr) != reg) {
                            plain = false;
                            break;
                        }
                    } else if (!effect.read ||
                               static_cast<u8>(effect.gpr) != src) {
                        plain = false;
                        break;
                    }
                }
                if (plain) {
                    return unified_prove_known_object(
                        cfg, structure, predecessors, block_index, local, src,
                        want, visiting);
                }
            }
        }
        if (want == KnownObjectKind::Command &&
            unified_is_command_global_load(ci.insn, eff, reg)) {
            KnownObjectProof proof;
            proof.ok = true;
            proof.concrete = true;
            return proof;
        }
        if (want == KnownObjectKind::Reg &&
            unified_is_reg_add_constant(ci.insn, eff, reg,
                                        kKnownRegSubobjectDisp)) {
            const KnownObjectProof inner = unified_prove_known_object(
                cfg, structure, predecessors, block_index, local, reg,
                KnownObjectKind::Command, visiting);
            if (inner.ok && inner.concrete) {
                KnownObjectProof proof;
                proof.ok = true;
                proof.concrete = true;
                return proof;
            }
        }
        return fail;
    }
    // No write in this block: every predecessor path must carry the same
    // (possibly null) provenance.
    const std::vector<std::size_t>& preds = predecessors[block_index];
    if (preds.empty()) {
        return fail;
    }
    visiting[block_index] = 1;
    KnownObjectProof result;
    result.ok = true;
    for (std::size_t pred : preds) {
        if (pred >= cfg.blocks.size()) {
            visiting[block_index] = 0;
            return fail;
        }
        const CfgBlock& pred_block = cfg.blocks[pred];
        const KnownObjectProof sub = unified_prove_known_object(
            cfg, structure, predecessors, pred,
            pred_block.insn_indices.size(), reg, want, visiting);
        if (!sub.ok) {
            visiting[block_index] = 0;
            return fail;
        }
        result.concrete = result.concrete || sub.concrete;
    }
    visiting[block_index] = 0;
    return result;
}

bool unified_is_vtable_slot_load(const DecodedInsn& insn,
                                 const InsnEffects& eff, u8 target_reg,
                                 u8* vtable_reg, std::int32_t* slot_disp) {
    if (insn.op != Op::Mov || insn.operand_count != 2 ||
        eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None || eff.is_lea || eff.is_fs0 ||
        eff.is_push || eff.is_pop || eff.is_call || eff.flags.read != 0 ||
        eff.flags.written != 0 || eff.flags.undefined != 0 ||
        insn.operands[1].kind != OperandKind::Mem || !eff.mem.has_value()) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) || dst != target_reg) {
        return false;
    }
    const ValidatedMemAccess& mem = *eff.mem;
    if (mem.kind != ValidatedMemKind::General || mem.width_bits != 32 ||
        !mem.read || mem.write || !mem.has_base || mem.has_index ||
        mem.segment != SegOverride::None || mem.is_lea_address ||
        mem.is_call_target || mem.disp < 0) {
        return false;
    }
    const u8 base = static_cast<u8>(mem.base);
    if (base >= 8 || base == static_cast<u8>(Gpr32::Esp) ||
        base == static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    // The slot load may overwrite its own vtable register
    // (`mov edx,[edx+0x10]`), which is the current Reg slot-4 shape.
    bool wrote = false;
    bool read_base = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.width_bits != 32 || effect.byte_offset != 0) {
            return false;
        }
        if (effect.write) {
            if (effect.read || static_cast<u8>(effect.gpr) != target_reg ||
                wrote) {
                return false;
            }
            wrote = true;
        } else if (effect.read) {
            if (static_cast<u8>(effect.gpr) != base || read_base) {
                return false;
            }
            read_base = true;
        } else {
            return false;
        }
    }
    if (!wrote || !read_base) {
        return false;
    }
    if (vtable_reg != nullptr) {
        *vtable_reg = base;
    }
    if (slot_disp != nullptr) {
        *slot_disp = mem.disp;
    }
    return true;
}

bool unified_is_vtable_pointer_load(const DecodedInsn& insn,
                                    const InsnEffects& eff, u8 vtable_reg,
                                    u8* object_reg, std::int32_t* load_disp) {
    if (insn.op != Op::Mov || insn.operand_count != 2 ||
        eff.role != InsnRole::Direct ||
        eff.structure != StructuralKind::None || eff.is_lea || eff.is_fs0 ||
        eff.is_push || eff.is_pop || eff.is_call || insn.operands[1].kind != OperandKind::Mem ||
        !eff.mem.has_value()) {
        return false;
    }
    u8 dst = 0;
    if (!union_is_gpr32(insn.operands[0], &dst) || dst != vtable_reg) {
        return false;
    }
    const ValidatedMemAccess& mem = *eff.mem;
    if (mem.kind != ValidatedMemKind::General || mem.width_bits != 32 ||
        !mem.read || mem.write || !mem.has_base || mem.has_index ||
        mem.segment != SegOverride::None || mem.is_lea_address ||
        mem.is_call_target) {
        return false;
    }
    const u8 base = static_cast<u8>(mem.base);
    if (base >= 8 || base == static_cast<u8>(Gpr32::Esp) ||
        base == static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    if (mem.disp != 0 && mem.disp != static_cast<std::int32_t>(kKnownRegSubobjectDisp)) {
        return false;
    }
    bool wrote = false;
    bool read_base = false;
    for (const ValidatedRegEffect& effect : eff.regs) {
        if (effect.width_bits != 32 || effect.byte_offset != 0) {
            return false;
        }
        if (effect.write) {
            if (effect.read || static_cast<u8>(effect.gpr) != vtable_reg ||
                wrote) {
                return false;
            }
            wrote = true;
        } else if (effect.read) {
            if (static_cast<u8>(effect.gpr) != base || read_base) {
                return false;
            }
            read_base = true;
        } else {
            return false;
        }
    }
    if (!wrote || !read_base) {
        return false;
    }
    if (object_reg != nullptr) {
        *object_reg = base;
    }
    if (load_disp != nullptr) {
        *load_disp = mem.disp;
    }
    return true;
}

bool unified_lookup_known_vtable_target(KnownVtableClass cls,
                                        std::int32_t slot_disp,
                                        guest_ea* target_ea) {
    guest_ea target = 0;
    if (cls == KnownVtableClass::Arg) {
        if (slot_disp != 0) {
            return false;
        }
        target = 0x00401C60u;
    } else if (cls == KnownVtableClass::Command) {
        if (slot_disp != 0) {
            return false;
        }
        target = 0x00414A90u;
    } else {
        switch (slot_disp) {
            case 0x04: target = 0x004904D0u; break;
            case 0x0C: target = 0x00492AB0u; break;
            case 0x10: target = 0x00492B00u; break;
            case 0x14: target = 0x00492BE0u; break;
            default: return false;
        }
    }
    if (target_ea != nullptr) {
        *target_ea = target;
    }
    return true;
}

// Match one Register call site against the confirmed current-WinMain vtable
// shapes. `call_pos` is the call's local position in `block`.
bool unified_match_known_vtable_call(
    const Cfg& cfg, const FunctionStructure& structure,
    const std::vector<std::vector<std::size_t>>& predecessors,
    std::size_t block_index, std::size_t call_pos, u8 target_reg,
    guest_ea* target_ea) {
    if (call_pos == 0 || block_index >= cfg.blocks.size()) {
        return false;
    }
    const CfgBlock& block = cfg.blocks[block_index];
    if (call_pos > block.insn_indices.size()) {
        return false;
    }
    const std::size_t setup_local = call_pos - 1;
    const std::size_t setup_index = block.insn_indices[setup_local];
    if (structure.has_prologue &&
        setup_index <= structure.prologue_last_index) {
        return false;
    }
    const CfgInsn& setup = cfg.insns[setup_index];
    u8 vtable_reg = 0;
    std::int32_t slot_disp = 0;
    if (!unified_is_vtable_slot_load(setup.insn, *setup.effects, target_reg,
                                     &vtable_reg, &slot_disp)) {
        return false;
    }
    // The vtable register's nearest write before the slot load must be one of
    // the two confirmed vtable-pointer loads and must be in this block.
    std::vector<u8> visiting(cfg.blocks.size(), 0);
    std::size_t vtable_load_local = setup_local;
    bool found_vtable_load = false;
    u8 object_reg = 0;
    std::int32_t load_disp = 0;
    KnownObjectProof object_proof;
    KnownVtableClass vtable_class = KnownVtableClass::Arg;
    for (std::size_t p = setup_local; p > 0; --p) {
        const std::size_t local = p - 1;
        const std::size_t insn_index = block.insn_indices[local];
        if (structure.has_prologue &&
            insn_index <= structure.prologue_last_index) {
            break;
        }
        const CfgInsn& ci = cfg.insns[insn_index];
        const InsnEffects& eff = *ci.effects;
        if (!unified_insn_writes_gpr(eff, vtable_reg)) {
            continue;
        }
        if (!unified_is_vtable_pointer_load(ci.insn, eff, vtable_reg,
                                            &object_reg, &load_disp)) {
            return false;
        }
        // The object register must carry its confirmed provenance before the
        // vtable-pointer load itself.
        if (load_disp == static_cast<std::int32_t>(kKnownRegSubobjectDisp)) {
            object_proof = unified_prove_known_object(
                cfg, structure, predecessors, block_index, local, object_reg,
                KnownObjectKind::Command, visiting);
            if (!object_proof.ok || !object_proof.concrete) {
                return false;
            }
            vtable_class = KnownVtableClass::Reg;
        } else if (object_reg == static_cast<u8>(Gpr32::Ecx)) {
            const KnownObjectProof command_proof = unified_prove_known_object(
                cfg, structure, predecessors, block_index, local, object_reg,
                KnownObjectKind::Command, visiting);
            const KnownObjectProof reg_proof = unified_prove_known_object(
                cfg, structure, predecessors, block_index, local, object_reg,
                KnownObjectKind::Reg, visiting);
            const bool is_command = command_proof.ok && command_proof.concrete;
            const bool is_reg = reg_proof.ok && reg_proof.concrete;
            if (is_command == is_reg) {
                return false;
            }
            vtable_class = is_command ? KnownVtableClass::Command
                                      : KnownVtableClass::Reg;
        } else {
            object_proof = unified_prove_known_object(
                cfg, structure, predecessors, block_index, local, object_reg,
                KnownObjectKind::Arg, visiting);
            if (!object_proof.ok || !object_proof.concrete) {
                return false;
            }
            vtable_class = KnownVtableClass::Arg;
        }
        // ECX must still be the this object at the call point (the slot load
        // happens after all this setups; verify before the target setup).
        const KnownObjectKind this_want =
            vtable_class == KnownVtableClass::Arg
                ? KnownObjectKind::Arg
                : (vtable_class == KnownVtableClass::Command
                       ? KnownObjectKind::Command
                       : KnownObjectKind::Reg);
        const KnownObjectProof this_proof = unified_prove_known_object(
            cfg, structure, predecessors, block_index, setup_local,
            static_cast<u8>(Gpr32::Ecx), this_want, visiting);
        if (!this_proof.ok || !this_proof.concrete) {
            return false;
        }
        vtable_load_local = local;
        found_vtable_load = true;
        break;
    }
    (void)vtable_load_local;
    if (!found_vtable_load) {
        return false;
    }
    return unified_lookup_known_vtable_target(vtable_class, slot_disp,
                                             target_ea);
}

bool unified_saved_contains(const FunctionStructure& structure, Gpr32 reg) {
    for (const UnifiedPrologueSaved& saved : structure.saved) {
        if (saved.reg == reg) {
            return true;
        }
    }
    return false;
}

bool unified_has_later_pop(const Cfg* cfg, std::size_t after_index,
                           Gpr32 reg) {
    for (std::size_t i = after_index + 1; i < cfg->insns.size(); ++i) {
        const InsnEffects& eff = *cfg->insns[i].effects;
        if (eff.is_pop && eff.pop_reg_index == reg) {
            return true;
        }
    }
    return false;
}

// Strict F2a frameless no-stack leaf closed table. This is the original leaf
// grammar: no push/pop/call/sub/add esp/EBP-ESP value use/fs:[0]/LEA, no
// EBP/ESP base or index, and only a 32-bit no-index general memory read or
// write (not RMW). Returns true only when every instruction passes.
bool unified_scan_no_stack_leaf(const Cfg& cfg) {
    for (std::size_t index = 0; index < cfg.insns.size(); ++index) {
        const InsnEffects& eff = *cfg.insns[index].effects;
        if (eff.is_push || eff.is_pop || eff.is_call || eff.is_lea ||
            eff.is_fs0 || eff.is_sub_esp_imm || eff.is_add_esp_imm) {
            return false;
        }
        if (eff.is_mov_ebp_esp || eff.is_mov_esp_ebp || eff.is_mov_reg_esp ||
            eff.is_mov_mem_ebp_esp || eff.is_xor_ebp) {
            return false;
        }
        for (const ValidatedRegEffect& reg : eff.regs) {
            if ((reg.gpr == Gpr32::Ebp || reg.gpr == Gpr32::Esp) &&
                (reg.read || reg.write)) {
                return false;
            }
        }
        if (eff.mem.has_value()) {
            const ValidatedMemAccess& mem = *eff.mem;
            if ((mem.has_base &&
                 (mem.base == Gpr32::Ebp || mem.base == Gpr32::Esp)) ||
                (mem.has_index &&
                 (mem.index == Gpr32::Ebp || mem.index == Gpr32::Esp))) {
                return false;
            }
            const bool frame_or_absolute =
                mem.kind == ValidatedMemKind::StackLocal ||
                mem.kind == ValidatedMemKind::StackArg ||
                mem.kind == ValidatedMemKind::FrameIndexed ||
                mem.kind == ValidatedMemKind::FrameOther ||
                mem.kind == ValidatedMemKind::Absolute;
            if (frame_or_absolute ||
                mem.kind != ValidatedMemKind::General || !mem.has_base ||
                mem.has_index || mem.width_bits != 32 ||
                (mem.read && mem.write)) {
                return false;
            }
        }
    }
    return true;
}

// Restricted frameless grammar (no EBP frame). It first records the contiguous
// entry callee-saved save prefix as Save pushes so the later call-cluster
// save/arg ambiguity check sees those registers as already saved (for example
// `push esi; push edi; ...; lea esi,[edi+disp]; push esi` keeps the second
// `push esi` as a call argument). Every instruction must fit the allow list;
// call-adjacent add esp cleanup and unclaimed body pushes are verified later
// in the structure pass after call clusters/body-save reclassification.
bool unified_scan_frameless(Cfg* cfg, FunctionStructure* structure,
                            std::size_t* fail_index,
                            std::string* fail_reason) {
    auto fail = [&](std::size_t index, std::string reason) {
        if (fail_index != nullptr) {
            *fail_index = index;
        }
        if (fail_reason != nullptr) {
            *fail_reason = std::move(reason);
        }
        return false;
    };
    // Entry save pre-recognition: only the contiguous leading callee-saved
    // register pushes at the function start are entry saves. Arbitrary later
    // callee-saved pushes are never pre-registered as entry saves.
    std::array<bool, 8> entry_saved{};
    for (std::size_t index = 0; index < cfg->insns.size(); ++index) {
        const InsnEffects& eff = *cfg->insns[index].effects;
        if (!(eff.is_push && eff.push_reg && !eff.push_ebp &&
              union_is_callee_saved(static_cast<u8>(eff.push_reg_index)))) {
            break;
        }
        const u8 reg = static_cast<u8>(eff.push_reg_index);
        if (entry_saved[reg]) {
            return fail(index, "callee-saved register is saved twice");
        }
        entry_saved[reg] = true;
        structure->push_roles[index] = UnifiedPushRole::Save;
        structure->saved.push_back(
            UnifiedPrologueSaved{eff.push_reg_index,
                                 cfg->insns[index].insn.ea});
    }
    for (std::size_t index = 0; index < cfg->insns.size(); ++index) {
        const InsnEffects& eff = *cfg->insns[index].effects;
        auto reject = [&](std::string reason) {
            return fail(index, std::move(reason));
        };
        if (eff.is_push) {
            if (eff.push_ebp) {
                return reject(
                    "push ebp is not part of a frameless function");
            }
            if (eff.mem.has_value()) {
                const ValidatedMemAccess& mem = *eff.mem;
                if ((mem.has_base &&
                     (mem.base == Gpr32::Ebp || mem.base == Gpr32::Esp)) ||
                    (mem.has_index &&
                     (mem.index == Gpr32::Ebp ||
                      mem.index == Gpr32::Esp)) ||
                    mem.kind != ValidatedMemKind::General) {
                    return reject(
                        "EBP/ESP/frame memory push is not part of a "
                        "frameless function");
                }
            }
        } else if (eff.is_pop) {
            if (!union_is_callee_saved(
                    static_cast<u8>(eff.pop_reg_index))) {
                return reject(
                    "pop of a non-callee-saved register is not part of a "
                    "frameless function");
            }
        } else if (eff.is_call) {
            if (eff.call_kind == CallTargetKind::Register &&
                (eff.call_target_reg == Gpr32::Ebp ||
                 eff.call_target_reg == Gpr32::Esp)) {
                return reject(
                    "call target register is EBP/ESP in a frameless "
                    "function");
            }
            if (eff.call_target_mem.has_value()) {
                const ValidatedMemAccess& mem = *eff.call_target_mem;
                const bool stack_or_frame =
                    mem.kind == ValidatedMemKind::StackLocal ||
                    mem.kind == ValidatedMemKind::StackArg ||
                    mem.kind == ValidatedMemKind::FrameIndexed ||
                    mem.kind == ValidatedMemKind::FrameOther;
                if (stack_or_frame ||
                    (mem.has_base &&
                     (mem.base == Gpr32::Ebp ||
                      mem.base == Gpr32::Esp)) ||
                    (mem.has_index &&
                     (mem.index == Gpr32::Ebp ||
                      mem.index == Gpr32::Esp))) {
                    return reject(
                        "call target cannot use EBP/ESP/Stack/Frame "
                        "addressing in a frameless function");
                }
            }
        } else if (eff.is_lea) {
            if (!eff.mem.has_value()) {
                return reject("LEA has no memory operand in a frameless "
                              "function");
            }
            const ValidatedMemAccess& mem = *eff.mem;
            if (mem.kind != ValidatedMemKind::General ||
                (mem.has_base &&
                 (mem.base == Gpr32::Ebp || mem.base == Gpr32::Esp)) ||
                (mem.has_index &&
                 (mem.index == Gpr32::Ebp ||
                  mem.index == Gpr32::Esp))) {
                return reject(
                    "LEA cannot use Absolute/EBP/ESP addressing in a "
                    "frameless function");
            }
        } else if (eff.is_lea_esp_noop) {
            return reject(
                "ESP is not part of a frameless function");
        } else if (eff.structure == StructuralKind::Leave) {
            return reject("leave is not part of a frameless function");
        } else if (eff.is_fs0) {
            return reject("fs:[0] is not part of a frameless function");
        } else if (eff.is_sub_esp_imm) {
            return reject("sub esp is not part of a frameless function");
        } else if (eff.is_mov_ebp_esp || eff.is_mov_esp_ebp ||
                   eff.is_mov_reg_esp || eff.is_mov_mem_ebp_esp ||
                   eff.is_xor_ebp) {
            return reject(
                "an EBP/ESP frame or value form is not part of a frameless "
                "function");
        }
        // add esp,imm is deferred: only a cleanup claimed by the immediately
        // preceding call is accepted (checked after call clusters).
        for (const ValidatedRegEffect& reg : eff.regs) {
            if ((reg.gpr == Gpr32::Ebp || reg.gpr == Gpr32::Esp) &&
                (reg.read || reg.write)) {
                return reject(
                    "a read/write of EBP or ESP is not part of a frameless "
                    "function");
            }
        }
        if (eff.mem.has_value() && !eff.is_lea && !eff.is_call) {
            const ValidatedMemAccess& mem = *eff.mem;
            if ((mem.has_base &&
                 (mem.base == Gpr32::Ebp || mem.base == Gpr32::Esp)) ||
                (mem.has_index &&
                 (mem.index == Gpr32::Ebp ||
                  mem.index == Gpr32::Esp))) {
                return reject(
                    "EBP/ESP-based memory is not part of a frameless "
                    "function");
            }
            const bool frame_or_absolute =
                mem.kind == ValidatedMemKind::StackLocal ||
                mem.kind == ValidatedMemKind::StackArg ||
                mem.kind == ValidatedMemKind::FrameIndexed ||
                mem.kind == ValidatedMemKind::FrameOther ||
                mem.kind == ValidatedMemKind::Absolute;
            if (frame_or_absolute ||
                mem.kind != ValidatedMemKind::General || !mem.has_base) {
                return reject(
                    "memory is not a general non-frame access in a "
                    "frameless function");
            }
            if (mem.read && mem.write) {
                return reject(
                    "read-modify-write memory is not part of a frameless "
                    "function");
            }
            if (mem.write && (mem.width_bits != 32 || mem.has_index)) {
                return reject(
                    "frameless memory writes are limited to 32-bit no-index "
                    "stores");
            }
        }
    }
    return true;
}

bool recognize_function_structure(Cfg* cfg, guest_ea function_ea,
                                  FunctionStructure* out,
                                  Diagnostic* diagnostic) {
    auto fail_fn = [&](const char* form, std::string reason) {
        return union_fail_diag(
            diagnostic,
            make_union_fn_diag(kDiagCodeFormUnsupported, form,
                               std::move(reason), function_ea));
    };
    auto fail_at = [&](const DecodedInsn& insn, const char* form,
                       std::string reason) {
        return union_fail_diag(
            diagnostic,
            make_union_insn_diag(insn, kDiagCodeFormUnsupported, form,
                                 std::move(reason), function_ea));
    };
    if (cfg->blocks.empty() || cfg->entry_block >= cfg->blocks.size()) {
        return fail_fn("frame_prologue", "CFG entry block is missing");
    }
    if (cfg->entry_block != 0) {
        return fail_fn("frame_prologue",
                       "CFG entry block is not the function entry block");
    }
    CfgBlock& entry = cfg->blocks[cfg->entry_block];
    if (entry.insn_indices.empty() || entry.insn_indices[0] != 0) {
        return fail_fn("frame_prologue",
                       "the function entry must start at instruction 0");
    }
    for (std::size_t i = 0; i < cfg->insns.size(); ++i) {
        if (!cfg->insns[i].effects.has_value()) {
            return fail_fn("frame_prologue",
                           "a classified instruction has no effects payload");
        }
    }
    const bool hotpatch_entry =
        !cfg->insns.empty() && cfg->insns[0].effects->is_hotpatch_nop;
    const std::size_t entry_push_index = hotpatch_entry ? 1u : 0u;
    bool entry_push_ebp = false;
    bool entry_mov_ebp = false;
    if (hotpatch_entry) {
        // Function-entry MSVC hotpatch nop: only the standard EBP prologue is
        // accepted behind it; anything else fails closed at the prefix.
        // WORKAROUND: EH/frameless frames are not supported with the hotpatch
        // entry prefix (only the standard EBP prologue is recognized).
        if (cfg->insns.size() < 3 ||
            !(cfg->insns[1].effects->is_push &&
              cfg->insns[1].effects->push_reg &&
              cfg->insns[1].effects->push_reg_index == Gpr32::Ebp) ||
            !cfg->insns[2].effects->is_mov_ebp_esp) {
            return fail_at(cfg->insns[0].insn, "frame_prologue",
                           "entry hotpatch nop must be followed by the "
                           "standard EBP prologue (push ebp; mov ebp,esp)");
        }
        entry_push_ebp = true;
        entry_mov_ebp = true;
    } else if (cfg->insns.size() >= 2) {
        const InsnEffects& first_eff = *cfg->insns[0].effects;
        const InsnEffects& second_eff = *cfg->insns[1].effects;
        entry_push_ebp =
            first_eff.is_push && first_eff.push_reg &&
            first_eff.push_reg_index == Gpr32::Ebp;
        entry_mov_ebp = second_eff.is_mov_ebp_esp;
    }

    // R2 S2b: frame shape selection is by instruction order/CFG shape only
    // (no scope/EA/name). A strict standard C++ EH prefix selects the EH frame
    // grammar; otherwise a standard EBP prefix selects the EBP grammar; a
    // proven no-stack leaf selects the F2a frameless grammar; anything else
    // fails closed with frame_prologue.
    bool eh_candidate = false;
    u8 eh_fs0_reg = 0;
    if (cfg->insns.size() >= entry_push_index + 6 && entry_push_ebp &&
        entry_mov_ebp) {
        const InsnEffects& e2 = *cfg->insns[entry_push_index + 2].effects;
        const InsnEffects& e3 = *cfg->insns[entry_push_index + 3].effects;
        const InsnEffects& e4 = *cfg->insns[entry_push_index + 4].effects;
        const InsnEffects& e5 = *cfg->insns[entry_push_index + 5].effects;
        eh_candidate =
            e2.is_push && e2.push_imm && e2.push_imm_value == 0xFFFFFFFFu &&
            e3.is_push && e3.push_imm && e4.is_fs0 && e4.fs0_read &&
            static_cast<u8>(e4.fs0_reg) != static_cast<u8>(Gpr32::Ebp) &&
            static_cast<u8>(e4.fs0_reg) != static_cast<u8>(Gpr32::Esp) &&
            e5.is_push && e5.push_reg && e5.push_reg_index == e4.fs0_reg;
        if (eh_candidate) {
            eh_fs0_reg = static_cast<u8>(e4.fs0_reg);
        }
    }
    if (hotpatch_entry && eh_candidate) {
        return fail_at(cfg->insns[0].insn, "frame_prologue",
                       "entry hotpatch nop is not accepted on a C++ EH frame");
    }
    FunctionStructure structure;
    structure.entry_push_index = entry_push_index;
    structure.push_roles.assign(cfg->insns.size(), UnifiedPushRole::None);
    std::size_t last = 1;
    if (eh_candidate) {
        structure.frame_kind = UnifiedFrameKind::EhFrame;
        structure.has_eh_frame_prologue = true;
        structure.push_roles[0] = UnifiedPushRole::Registration;
        structure.push_roles[2] = UnifiedPushRole::Registration;
        structure.push_roles[3] = UnifiedPushRole::Registration;
        structure.push_roles[5] = UnifiedPushRole::Registration;
        EhFramePrologueFacts& prologue = structure.eh_prologue;
        prologue.push_minus_one_ea = cfg->insns[2].insn.ea;
        prologue.push_handler_ea = cfg->insns[3].insn.ea;
        prologue.handler_push_imm = cfg->insns[3].effects->push_imm_value;
        prologue.fs0_read_ea = cfg->insns[4].insn.ea;
        prologue.fs0_push_ea = cfg->insns[5].insn.ea;

        std::array<bool, 8> written_in_prologue{};
        std::array<bool, 8> saved_once{};
        written_in_prologue[eh_fs0_reg] = true;
        std::size_t index = 6;
        bool gs_seen = false;
        bool found_node = false;
        while (index < cfg->insns.size()) {
            const InsnEffects& eff = *cfg->insns[index].effects;
            if (eff.is_sub_esp_imm) {
                structure.push_roles[index] = UnifiedPushRole::None;
                last = index;
                ++index;
                continue;
            }
            if (eff.is_lea) {
                found_node = true;
                break;
            }
            if (eff.is_push) {
                if (eff.push_ebp) {
                    return fail_at(cfg->insns[index].insn,
                                   "eh_frame_prologue",
                                   "push ebp appears outside the prologue "
                                   "entry");
                }
                if (!eff.push_reg) {
                    return fail_at(cfg->insns[index].insn,
                                   "eh_frame_prologue",
                                   "an immediate push is not a frame-setup "
                                   "operation");
                }
                const u8 reg = static_cast<u8>(eff.push_reg_index);
                if (reg == static_cast<u8>(Gpr32::Esp)) {
                    return fail_at(cfg->insns[index].insn,
                                   "eh_frame_prologue",
                                   "push esp is dynamic ESP");
                }
                const bool callee = union_is_callee_saved(reg);
                if (callee && !saved_once[reg] &&
                    !written_in_prologue[reg]) {
                    saved_once[reg] = true;
                    structure.push_roles[index] = UnifiedPushRole::Save;
                    structure.saved.push_back(UnifiedPrologueSaved{
                        eff.push_reg_index, cfg->insns[index].insn.ea});
                } else {
                    structure.push_roles[index] = UnifiedPushRole::Temp;
                }
                last = index;
                ++index;
                continue;
            }
            // GS cookie triple: mov rB,[abs32]; xor rB,ebp; then either
            // mov [ebp+neg],rB (GS cookie local slot) or push rB (GS cookie
            // stack slot popped by the epilogue).
            u8 abs_reg = 0;
            const bool is_abs_read =
                cfg->insns[index].insn.op == Op::Mov && !eff.is_lea &&
                !eff.is_fs0 && eff.mem.has_value() &&
                eff.mem->kind == ValidatedMemKind::Absolute &&
                eff.mem->width_bits == 32 && eff.mem->read &&
                !eff.mem->write &&
                unified_single_write_reg(eff, &abs_reg);
            if (is_abs_read) {
                if (gs_seen) {
                    return fail_at(cfg->insns[index].insn,
                                   "eh_frame_prologue",
                                   "more than one GS cookie setup triple");
                }
                if (index + 2 >= cfg->insns.size()) {
                    return fail_at(cfg->insns[index].insn,
                                   "eh_frame_prologue",
                                   "truncated GS cookie setup triple");
                }
                const InsnEffects& middle =
                    *cfg->insns[index + 1].effects;
                const InsnEffects& last_insn =
                    *cfg->insns[index + 2].effects;
                u8 local_reg = 0;
                const bool middle_ok =
                    cfg->insns[index + 1].insn.op == Op::Xor &&
                    middle.is_xor_ebp &&
                    static_cast<u8>(middle.xor_ebp_reg) == abs_reg;
                const bool last_ok =
                    cfg->insns[index + 2].insn.op == Op::Mov &&
                    !last_insn.is_lea && !last_insn.is_fs0 &&
                    last_insn.mem.has_value() &&
                    last_insn.mem->kind == ValidatedMemKind::StackLocal &&
                    last_insn.mem->width_bits == 32 &&
                    last_insn.mem->write && !last_insn.mem->read &&
                    unified_single_read_reg(last_insn, &local_reg) &&
                    local_reg == abs_reg;
                // Third form: push rB (the GS cookie stack slot). `push_reg`
                // excludes immediate/memory pushes; `push esp` is rejected by
                // the classifier; `push ebp` cannot match abs_reg (EBP is not
                // a value GPR), and `!push_ebp` is a redundant guard.
                const bool last_push_ok =
                    cfg->insns[index + 2].insn.op == Op::Push &&
                    last_insn.is_push && last_insn.push_reg &&
                    static_cast<u8>(last_insn.push_reg_index) == abs_reg &&
                    !last_insn.push_ebp;
                if (!middle_ok || (!last_ok && !last_push_ok)) {
                    return fail_at(cfg->insns[index].insn,
                                   "eh_frame_prologue",
                                   "malformed GS cookie setup triple");
                }
                if (last_push_ok) {
                    structure.push_roles[index + 2] =
                        UnifiedPushRole::Temp;
                }
                gs_seen = true;
                written_in_prologue[abs_reg] = true;
                last = index + 2;
                index += 3;
                continue;
            }
            return fail_at(cfg->insns[index].insn, "eh_frame_prologue",
                           "instruction is not a standard C++ EH "
                           "frame-setup operation");
        }
        if (!found_node) {
            return fail_fn("eh_frame_prologue",
                           "the standard C++ EH prologue requires "
                           "lea r,[ebp+neg] after frame setup");
        }
        const InsnEffects& lea = *cfg->insns[index].effects;
        if (!(lea.mem.has_value() && lea.mem->has_base &&
              lea.mem->base == Gpr32::Ebp && !lea.mem->has_index &&
              lea.mem->disp < 0 && lea.mem->width_bits == 32)) {
            return fail_at(cfg->insns[index].insn, "eh_frame_prologue",
                           "the EH node lea must be lea r,[ebp+negative "
                           "disp] without an index");
        }
        u8 node_reg = 0;
        if (!unified_single_write_reg(lea, &node_reg)) {
            return fail_at(cfg->insns[index].insn, "eh_frame_prologue",
                           "the EH node lea must write one non-frame GPR");
        }
        if (index + 1 >= cfg->insns.size()) {
            return fail_at(cfg->insns[index].insn, "eh_frame_prologue",
                           "the EH node lea is not followed by "
                           "mov fs:[0],r");
        }
        const InsnEffects& fs_write = *cfg->insns[index + 1].effects;
        if (!(fs_write.is_fs0 && fs_write.fs0_write &&
              static_cast<u8>(fs_write.fs0_reg) == node_reg)) {
            return fail_at(cfg->insns[index + 1].insn, "eh_frame_prologue",
                           "the EH node registration must be mov fs:[0],r "
                           "with the lea destination register");
        }
        prologue.node_lea_ea = cfg->insns[index].insn.ea;
        prologue.node_ebp_disp = lea.mem->disp;
        prologue.fs0_write_ea = cfg->insns[index + 1].insn.ea;
        last = index + 1;
        // First `mov [ebp+disp],esp` anywhere in the frame (the EH prologue
        // facts record it regardless of whether it lands just after setup or
        // later in the body, matching the existing EH analyzer capability).
        for (std::size_t i = 0; i < cfg->insns.size(); ++i) {
            const InsnEffects& eff = *cfg->insns[i].effects;
            if (eff.is_mov_mem_ebp_esp && eff.mem.has_value()) {
                prologue.esp_capture_ea = cfg->insns[i].insn.ea;
                prologue.esp_capture_ebp_disp = eff.mem->disp;
                break;
            }
        }
    } else if (entry_push_ebp && entry_mov_ebp) {
        structure.push_roles[entry_push_index] = UnifiedPushRole::Registration;
        // R2 S2a review M1: the prologue is only the sequential setup prefix
        // at instruction indices 0..last. Compute it in instruction order (not
        // by trusting the entry block's index list), then fail closed on any
        // control flow into that region.
        last = entry_push_index + 1;
        for (std::size_t index = entry_push_index + 2;
             index < cfg->insns.size(); ++index) {
            const InsnEffects& eff = *cfg->insns[index].effects;
            if (eff.is_sub_esp_imm) {
                structure.push_roles[index] = UnifiedPushRole::None;
                last = index;
                continue;
            }
            if (eff.is_push && eff.push_reg && !eff.push_ebp &&
                union_is_callee_saved(
                    static_cast<u8>(eff.push_reg_index))) {
                structure.push_roles[index] = UnifiedPushRole::Save;
                structure.saved.push_back(
                    UnifiedPrologueSaved{eff.push_reg_index,
                                         cfg->insns[index].insn.ea});
                last = index;
                continue;
            }
            break;
        }
    } else {
        // Detect order: strict F2a frameless no-stack leaf first, then the
        // restricted frameless frame. Both are frameless (has_prologue=false,
        // prologue_last_index=0, instruction 0 is ordinary body code). If
        // neither grammar fits, fail closed with the existing frame_prologue
        // form (no new diagnostic code/form; ESP-relative memory already
        // failed earlier at classification with gen.esp_unsupported).
        if (unified_scan_no_stack_leaf(*cfg)) {
            structure.frame_kind = UnifiedFrameKind::FramelessNoStack;
            structure.has_prologue = false;
            last = 0;
        } else {
            std::size_t frameless_fail_index = 0;
            std::string frameless_fail_reason;
            if (unified_scan_frameless(cfg, &structure,
                                       &frameless_fail_index,
                                       &frameless_fail_reason)) {
                structure.frame_kind = UnifiedFrameKind::Frameless;
                structure.has_prologue = false;
                last = 0;
            } else {
                return fail_at(
                    cfg->insns[frameless_fail_index].insn, "frame_prologue",
                    std::move(frameless_fail_reason));
            }
        }
    }
    structure.prologue_last_index = last;
    const char* prologue_form =
        structure.frame_kind == UnifiedFrameKind::EhFrame
            ? "eh_frame_prologue"
            : "frame_prologue";

    // No CFG edge may target the prologue region (entry back edges, jumps to
    // setup instructions, or any split-out setup block). Report the branching
    // instruction at its exact EA with the named frame_prologue form.
    for (const CfgBlock& block : cfg->blocks) {
        if (block.insn_indices.empty()) {
            continue;
        }
        for (std::size_t successor : block.successors) {
            if (successor >= cfg->blocks.size()) {
                continue;
            }
            const CfgBlock& target = cfg->blocks[successor];
            if (target.insn_indices.empty()) {
                continue;
            }
            const std::size_t target_index = target.insn_indices.front();
            const std::size_t source_index = block.insn_indices.back();
            // Sequential fallthrough inside the setup prefix (source p ->
            // p+1) is the legitimate prologue order; only a non-sequential
            // edge into 0..last is a control-flow entry into the prologue.
            if (structure.has_prologue && target_index <= last &&
                target_index != source_index + 1) {
                return fail_at(
                    cfg->insns[source_index].insn, prologue_form,
                    "control flow enters the function prologue region at " +
                        union_format_ea(cfg->insns[target_index].insn.ea));
            }
        }
    }
    // The sequential prologue may cross a NormalBody range boundary (a
    // sequential fallthrough between blocks is not control-flow entry into
    // the prologue). Its indices are still skipped as prologue in every
    // block, so a split-out setup is never executed as body code; only
    // non-sequential edges above are rejected.
    (void)entry;

    // R2 S2b body fs:[0] policy: an EH frame accepts body fs:[0] only as the
    // node-restore epilogue pair (the same block's immediately preceding
    // instruction loads the EH node slot [ebp+node_disp] into the register the
    // fs:[0] write stores). Every other body fs:[0] read/write fails closed
    // with the named frame_body_fs0 form (no new FS/GS capability).
    structure.body_eh_epilogue_fs0.assign(cfg->insns.size(), 0);
    if (structure.frame_kind == UnifiedFrameKind::EhFrame) {
        for (const CfgBlock& block : cfg->blocks) {
            const std::vector<std::size_t>& indices = block.insn_indices;
            for (std::size_t pos = 0; pos < indices.size(); ++pos) {
                const std::size_t idx = indices[pos];
                if (idx <= last) {
                    continue;
                }
                const InsnEffects& eff = *cfg->insns[idx].effects;
                if (!eff.is_fs0) {
                    continue;
                }
                bool allowed = false;
                if (pos > 0 && eff.fs0_write) {
                    const std::size_t prev_index = indices[pos - 1];
                    if (prev_index + 1 == idx && prev_index > last) {
                        const DecodedInsn& prev_insn =
                            cfg->insns[prev_index].insn;
                        const InsnEffects& prev =
                            *cfg->insns[prev_index].effects;
                        u8 load_reg = 0;
                        if (prev_insn.op == Op::Mov && !prev.is_lea &&
                            !prev.is_fs0 && prev.mem.has_value() &&
                            prev.mem->kind == ValidatedMemKind::StackLocal &&
                            !prev.mem->has_index &&
                            prev.mem->disp ==
                                structure.eh_prologue.node_ebp_disp &&
                            prev.mem->width_bits == 32 && prev.mem->read &&
                            !prev.mem->write &&
                            unified_single_write_reg(prev, &load_reg) &&
                            load_reg == static_cast<u8>(eff.fs0_reg)) {
                            allowed = true;
                        }
                    }
                }
                if (!allowed) {
                    return fail_at(
                        cfg->insns[idx].insn, "frame_body_fs0",
                        "fs:[0] appears outside the EH prologue/node "
                        "registration and its node-restore epilogue pair");
                }
                structure.body_eh_epilogue_fs0[idx] = 1;
            }
        }
    }

    // Authoritative legacy-form roles.
    for (std::size_t i = 0; i < cfg->insns.size(); ++i) {
        InsnEffects& eff = *cfg->insns[i].effects;
        if (eff.is_push) {
            eff.role = InsnRole::Structural;
            if (structure.has_prologue && i == structure.entry_push_index) {
                eff.structure = StructuralKind::PushEbp;
            } else if (structure.push_roles[i] == UnifiedPushRole::Save) {
                eff.structure = StructuralKind::PushCalleeSaved;
            } else if (structure.frame_kind == UnifiedFrameKind::EhFrame &&
                       i <= last &&
                       (structure.push_roles[i] ==
                            UnifiedPushRole::Registration ||
                        structure.push_roles[i] == UnifiedPushRole::Temp)) {
                eff.structure = StructuralKind::None;
            } else {
                eff.structure = StructuralKind::PushCallArg;
                structure.push_roles[i] = UnifiedPushRole::Body;
            }
        } else if (eff.is_pop) {
            eff.role = InsnRole::Structural;
            const u8 reg = static_cast<u8>(eff.pop_reg_index);
            if (eff.pop_reg_index == Gpr32::Ebp) {
                eff.structure = StructuralKind::PopEbp;
            } else if (union_is_callee_saved(reg)) {
                eff.structure = StructuralKind::PopCalleeSaved;
            } else {
                eff.structure = StructuralKind::None;
            }
        } else if (eff.is_call) {
            eff.role = InsnRole::Structural;
            eff.structure = eff.call_kind == CallTargetKind::Direct
                                ? StructuralKind::CallDirect
                                : StructuralKind::None;
        } else if (eff.is_add_esp_imm) {
            eff.role = InsnRole::Structural;
            eff.structure = StructuralKind::None;
        } else if (eff.is_sub_esp_imm) {
            eff.role = InsnRole::Structural;
            eff.structure = StructuralKind::SubEspImm;
        } else if (eff.is_mov_ebp_esp) {
            eff.role = InsnRole::Structural;
            eff.structure = StructuralKind::SetFrameBase;
        } else if (eff.is_mov_esp_ebp) {
            eff.role = InsnRole::Structural;
            eff.structure = StructuralKind::RestoreStack;
        } else if (eff.structure == StructuralKind::Ret ||
                   eff.structure == StructuralKind::RetImm) {
            eff.role = InsnRole::Structural;
        }
    }

    // Body push ebp / mov ebp,esp are prologue-only.
    for (std::size_t i =
             structure.has_prologue ? structure.prologue_last_index + 1 : 0;
         i < cfg->insns.size(); ++i) {
        const InsnEffects& eff = *cfg->insns[i].effects;
        if (eff.is_mov_ebp_esp) {
            return fail_at(cfg->insns[i].insn, prologue_form,
                           "mov ebp,esp appears outside the prologue");
        }
        if (eff.is_push && eff.push_reg && eff.push_reg_index == Gpr32::Ebp) {
            return fail_at(cfg->insns[i].insn, prologue_form,
                           "push ebp appears outside the prologue");
        }
    }

    // Call clusters for every call kind: adjacent same-block body pushes are
    // arguments (last push = args[0] = stack_off 0); an immediately following
    // add esp,imm is the single cleanup.
    std::vector<u8> cleanup_claimed(cfg->insns.size(), 0);
    std::vector<u8> call_arg_push(cfg->insns.size(), 0);
    // WORKAROUND: predecessor lists are only used by the narrow known-vtable
    // provenance proof below; no other analysis consumes them.
    std::vector<std::vector<std::size_t>> block_predecessors(
        cfg->blocks.size());
    for (std::size_t b = 0; b < cfg->blocks.size(); ++b) {
        for (std::size_t succ : cfg->blocks[b].successors) {
            if (succ < block_predecessors.size()) {
                block_predecessors[succ].push_back(b);
            }
        }
    }
    for (std::size_t block_index = 0; block_index < cfg->blocks.size();
         ++block_index) {
        const CfgBlock& block = cfg->blocks[block_index];
        const std::vector<std::size_t>& indices = block.insn_indices;
        for (std::size_t pos = 0; pos < indices.size(); ++pos) {
            const std::size_t call_index = indices[pos];
            const InsnEffects& call_eff = *cfg->insns[call_index].effects;
            if (!call_eff.is_call) {
                continue;
            }
            const DecodedInsn& call_insn = cfg->insns[call_index].insn;
            CallSiteFact site;
            site.ea = call_insn.ea;
            site.kind = call_eff.call_kind;
            site.caller_saved_writes = abi::RegSet::of(abi::Reg::EAX)
                                           .with(abi::Reg::ECX)
                                           .with(abi::Reg::EDX);
            if (call_eff.call_kind == CallTargetKind::Direct) {
                site.target_ea = call_eff.call_target_ea;
            } else if (call_eff.call_kind == CallTargetKind::Register) {
                site.target_reg =
                    union_any_reg(static_cast<u8>(call_eff.call_target_reg));
            } else if (call_eff.call_target_mem.has_value()) {
                const ValidatedMemAccess& mem = *call_eff.call_target_mem;
                site.target_has_base = mem.has_base;
                if (mem.has_base) {
                    site.target_base = union_any_reg(static_cast<u8>(mem.base));
                }
                site.target_has_index = mem.has_index;
                if (mem.has_index) {
                    site.target_index =
                        union_any_reg(static_cast<u8>(mem.index));
                    site.target_scale = mem.scale;
                }
                site.target_disp = mem.disp;
            }
            if (site.kind == CallTargetKind::Register) {
                const u8 target_gpr =
                    static_cast<u8>(call_eff.call_target_reg);
                for (std::size_t back = pos; back > 0; --back) {
                    const std::size_t prev_index = indices[back - 1];
                    if (structure.has_prologue &&
                        prev_index <= structure.prologue_last_index) {
                        break;
                    }
                    const InsnEffects& prev =
                        *cfg->insns[prev_index].effects;
                    const DecodedInsn& prev_insn =
                        cfg->insns[prev_index].insn;
                    bool writes_target = false;
                    for (const ValidatedRegEffect& effect : prev.regs) {
                        if (effect.write &&
                            static_cast<u8>(effect.gpr) == target_gpr) {
                            writes_target = true;
                            break;
                        }
                    }
                    if (prev.is_pop &&
                        static_cast<u8>(prev.pop_reg_index) == target_gpr) {
                        writes_target = true;
                    }
                    if (prev.is_call && !union_is_callee_saved(target_gpr)) {
                        writes_target = true;
                    }
                    if (!writes_target) {
                        continue;
                    }
                    if (prev_insn.op == Op::Mov && prev.mem.has_value() &&
                        !prev.is_lea && !prev.is_fs0 &&
                        prev.mem->kind == ValidatedMemKind::Absolute &&
                        prev.mem->read && !prev.mem->write &&
                        prev.mem->width_bits == 32 &&
                        !prev.mem->has_base && !prev.mem->has_index) {
                        site.target_reg_abs_source = static_cast<guest_ea>(
                            static_cast<u32>(prev.mem->disp));
                    }
                    break;
                }
            }
            std::size_t back = pos;
            std::vector<std::size_t> collected_push_indices;
            bool skipped_ecx_setup = false;
            bool skipped_register_target_setup = false;
            u8 register_target_gpr = 0;
            u8 clobbered_gprs_mask = 0;
            u32 value_computation_count = 0;
            bool has_pending_push_reg = false;
            u8 pending_push_reg = 0;
            bool clobber_abandon = false;
            // WORKAROUND: try to resolve this Register call as one of the
            // confirmed current-WinMain vtable calls. Only exact shapes are
            // rewritten to the existing Direct form; everything else stays
            // Register/Memory and fails closed downstream.
            const CallTargetKind original_kind = site.kind;
            const abi::Reg original_target_reg = site.target_reg;
            const guest_ea original_target_ea = site.target_ea;
            const guest_ea original_abs_source = site.target_reg_abs_source;
            bool vtable_resolved = false;
            bool vtable_skipped_ecx_setup = false;
            if (site.kind == CallTargetKind::Register && pos > 0) {
                guest_ea vtable_target_ea = 0;
                if (unified_match_known_vtable_call(
                        *cfg, structure, block_predecessors, block_index, pos,
                        static_cast<u8>(call_eff.call_target_reg),
                        &vtable_target_ea)) {
                    vtable_resolved = true;
                    site.kind = CallTargetKind::Direct;
                    site.target_ea = vtable_target_ea;
                    site.target_reg = abi::Reg::NONE;
                    site.target_reg_abs_source = 0;
                }
            }
            if (vtable_resolved) {
                // Consume the vtable slot target setup (kept as an ordinary
                // node) and, when present, the immediately preceding ECX this
                // setup (`mov ecx,objreg`).
                --back;
                if (back > 0) {
                    const std::size_t maybe_index = indices[back - 1];
                    if (!(structure.has_prologue &&
                          maybe_index <= structure.prologue_last_index)) {
                        const InsnEffects& maybe_eff =
                            *cfg->insns[maybe_index].effects;
                        const DecodedInsn& maybe_insn =
                            cfg->insns[maybe_index].insn;
                        if (unified_is_ecx_setup(maybe_insn, maybe_eff)) {
                            vtable_skipped_ecx_setup = true;
                            --back;
                        } else if (back > 1 &&
                                   unified_is_reg_add_constant(
                                       maybe_insn, maybe_eff,
                                       static_cast<u8>(Gpr32::Ecx),
                                       kKnownRegSubobjectDisp)) {
                            // Current Reg shape: `mov ecx,[0x55E1BC];
                            // add ecx,0xAA514` immediately before the slot
                            // load (the vtable pointer was already loaded
                            // earlier into another register).
                            const std::size_t prev_index = indices[back - 2];
                            if (!(structure.has_prologue &&
                                  prev_index <=
                                      structure.prologue_last_index)) {
                                const InsnEffects& prev_eff =
                                    *cfg->insns[prev_index].effects;
                                const DecodedInsn& prev_insn =
                                    cfg->insns[prev_index].insn;
                                if (unified_is_command_global_load(
                                        prev_insn, prev_eff,
                                        static_cast<u8>(Gpr32::Ecx))) {
                                    vtable_skipped_ecx_setup = true;
                                    back -= 2;
                                }
                            }
                        }
                    }
                }
                skipped_ecx_setup = vtable_skipped_ecx_setup;
            } else if (site.kind == CallTargetKind::Direct && back > 0) {
                const std::size_t setup_index = indices[back - 1];
                if (!(structure.has_prologue &&
                      setup_index <= structure.prologue_last_index)) {
                    const InsnEffects& setup_eff =
                        *cfg->insns[setup_index].effects;
                    const DecodedInsn& setup_insn =
                        cfg->insns[setup_index].insn;
                    if (unified_is_ecx_setup(setup_insn, setup_eff)) {
                        skipped_ecx_setup = true;
                        --back;
                    }
                }
            } else if (site.kind == CallTargetKind::Register && back > 0) {
                const std::size_t setup_index = indices[back - 1];
                if (!(structure.has_prologue &&
                      setup_index <= structure.prologue_last_index)) {
                    const InsnEffects& setup_eff =
                        *cfg->insns[setup_index].effects;
                    const DecodedInsn& setup_insn =
                        cfg->insns[setup_index].insn;
                    const u8 target_gpr =
                        static_cast<u8>(call_eff.call_target_reg);
                    if (unified_is_register_call_target_setup(
                            setup_insn, setup_eff, target_gpr)) {
                        skipped_register_target_setup = true;
                        register_target_gpr = target_gpr;
                        --back;
                    }
                }
            }
            while (back > 0) {
                const std::size_t prev_index = indices[back - 1];
                if (structure.has_prologue &&
                    prev_index <= structure.prologue_last_index) {
                    break;
                }
                const InsnEffects& prev_eff =
                    *cfg->insns[prev_index].effects;
                if (prev_eff.is_push) {
                    // A push already assigned a non-body prologue/save role is
                    // not a call argument: stop the cluster instead of giving
                    // one push both identities (entry Save + call arg).
                    const UnifiedPushRole prev_role =
                        structure.push_roles[prev_index];
                    if (prev_role == UnifiedPushRole::Save ||
                        prev_role == UnifiedPushRole::Registration ||
                        prev_role == UnifiedPushRole::Temp) {
                        break;
                    }
                    if (prev_eff.push_reg) {
                        const u8 reg =
                            static_cast<u8>(prev_eff.push_reg_index);
                        if ((clobbered_gprs_mask &
                             static_cast<u8>(1u << reg)) != 0) {
                            // The register was rewritten by a skipped value
                            // computation between this push and the call; P7
                            // reads the register at the call point, so the
                            // pushed value would no longer match the call-time
                            // value.
                            clobber_abandon = true;
                            break;
                        }
                    }
                    CallArgFact arg;
                    arg.source_ea = cfg->insns[prev_index].insn.ea;
                    arg.width_bits = 32;
                    arg.stack_off = static_cast<u32>(site.args.size() * 4u);
                    if (prev_eff.push_imm) {
                        arg.kind = CallArgFact::Kind::Imm32;
                        arg.imm = prev_eff.push_imm_value;
                    } else if (prev_eff.push_reg) {
                        arg.kind = CallArgFact::Kind::Gpr;
                        arg.gpr = prev_eff.push_reg_index;
                    } else if (prev_eff.mem.has_value() &&
                               prev_eff.mem->kind ==
                                   ValidatedMemKind::StackArg) {
                        arg.kind = CallArgFact::Kind::StackArg;
                        arg.stack_disp = prev_eff.mem->disp;
                    } else {
                        break;
                    }
                    site.args.push_back(arg);
                    call_arg_push[prev_index] = 1;
                    collected_push_indices.push_back(prev_index);
                    has_pending_push_reg = prev_eff.push_reg;
                    if (prev_eff.push_reg) {
                        pending_push_reg =
                            static_cast<u8>(prev_eff.push_reg_index);
                    }
                    --back;
                    continue;
                }
                if (!vtable_resolved &&
                    site.kind == CallTargetKind::Direct &&
                    has_pending_push_reg &&
                    value_computation_count <
                        kMaxCallArgValueComputations &&
                    unified_is_call_arg_value_computation(
                        cfg->insns[prev_index].insn, prev_eff,
                        pending_push_reg)) {
                    clobbered_gprs_mask |=
                        static_cast<u8>(1u << pending_push_reg);
                    ++value_computation_count;
                    --back;
                    continue;
                }
                break;
            }
            bool abandon = clobber_abandon;
            if (!abandon && skipped_ecx_setup && !site.args.empty()) {
                for (const std::size_t push_index : collected_push_indices) {
                    const InsnEffects& push_eff =
                        *cfg->insns[push_index].effects;
                    if (push_eff.push_reg &&
                        push_eff.push_reg_index == Gpr32::Ecx) {
                        abandon = true;
                        break;
                    }
                }
            }
            if (!abandon && skipped_register_target_setup &&
                !site.args.empty()) {
                for (const std::size_t push_index : collected_push_indices) {
                    const InsnEffects& push_eff =
                        *cfg->insns[push_index].effects;
                    if (push_eff.push_reg &&
                        static_cast<u8>(push_eff.push_reg_index) ==
                            register_target_gpr) {
                        // The target setup overwrites the pushed register, so
                        // the pushed value is not the call-point target value.
                        abandon = true;
                        break;
                    }
                }
            }
            if (!abandon && !site.args.empty() &&
                (skipped_ecx_setup || skipped_register_target_setup ||
                 value_computation_count > 0)) {
                for (const std::size_t push_index : collected_push_indices) {
                    const InsnEffects& push_eff =
                        *cfg->insns[push_index].effects;
                    if (push_eff.push_reg &&
                        union_is_callee_saved(
                            static_cast<u8>(push_eff.push_reg_index)) &&
                        !unified_saved_contains(
                            structure, push_eff.push_reg_index) &&
                        unified_has_later_pop(cfg, push_index,
                                              push_eff.push_reg_index)) {
                        // WORKAROUND: call-cluster scanning runs before the
                        // body-save reclassification below, so structure.saved
                        // only holds prologue/EH saves here. A not-yet-saved
                        // callee-saved push with a matching later pop may be a
                        // real body save; abandon the cross-setup collection
                        // and leave it to the original Save logic.
                        abandon = true;
                        break;
                    }
                }
            }
            if (abandon) {
                for (const std::size_t push_index : collected_push_indices) {
                    call_arg_push[push_index] = 0;
                }
                site.args.clear();
                if (vtable_resolved) {
                    // The matched vtable call could not collect its arguments;
                    // leave the original Register fact untouched so the
                    // resolver fails closed instead of using a partial rewrite.
                    site.kind = original_kind;
                    site.target_ea = original_target_ea;
                    site.target_reg = original_target_reg;
                    site.target_reg_abs_source = original_abs_source;
                    vtable_resolved = false;
                }
            } else if (!site.args.empty()) {
                if (skipped_ecx_setup) {
                    site.args_across_ecx_setup = true;
                }
                if (value_computation_count > 0) {
                    site.args_across_value_computation = true;
                }
            }
            if (vtable_resolved) {
                // The confirmed targets are thiscall (index-0 Reg ECX); keep
                // the resolver's thiscall shape requirement active.
                site.args_across_ecx_setup = true;
            }
            if (pos + 1 < indices.size()) {
                const std::size_t next_index = indices[pos + 1];
                const InsnEffects& next_eff =
                    *cfg->insns[next_index].effects;
                if ((!structure.has_prologue ||
                     next_index > structure.prologue_last_index) &&
                    next_eff.is_add_esp_imm) {
                    site.has_cleanup = true;
                    site.cleanup_ea = cfg->insns[next_index].insn.ea;
                    site.cleanup_bytes =
                        static_cast<u32>(cfg->insns[next_index]
                                             .insn.operands[1]
                                             .imm &
                                         0xFFFFFFFFu);
                    cleanup_claimed[next_index] = 1;
                    InsnEffects& claimed = *cfg->insns[next_index].effects;
                    claimed.role = InsnRole::Structural;
                    claimed.structure = StructuralKind::AddEspImm;
                }
            }
            site.fallthrough_ea =
                static_cast<guest_ea>(call_insn.ea + call_insn.length);
            site.in_eh_funclet = false;
            site.return_consumption_analyzed = false;
            structure.call_sites.push_back(std::move(site));
        }
    }
    // Callee-saved pushes that are not call-argument pushes are saves even
    // when they are not in the contiguous prologue (conditional/shrink-wrapped
    // saves). The dataflow still requires a matching pop before return.
    for (std::size_t i = 0; i < cfg->insns.size(); ++i) {
        if (call_arg_push[i] != 0) {
            continue;
        }
        InsnEffects& eff = *cfg->insns[i].effects;
        if (!eff.is_push || !eff.push_reg ||
            structure.push_roles[i] != UnifiedPushRole::Body) {
            continue;
        }
        const u8 reg = static_cast<u8>(eff.push_reg_index);
        if (!union_is_callee_saved(reg)) {
            continue;
        }
        bool already_saved = false;
        for (const UnifiedPrologueSaved& saved : structure.saved) {
            if (saved.reg == eff.push_reg_index) {
                already_saved = true;
                break;
            }
        }
        if (already_saved) {
            continue;
        }
        structure.push_roles[i] = UnifiedPushRole::Save;
        structure.saved.push_back(
            UnifiedPrologueSaved{eff.push_reg_index,
                                 cfg->insns[i].insn.ea});
        eff.structure = StructuralKind::PushCalleeSaved;
    }

    // Restricted frameless fail-closed checks that need the call clusters and
    // body-save reclassification: every body push must be a claimed call
    // argument (or have been reclassified as a callee-saved save), and every
    // add esp,imm must be the cleanup claimed by the immediately preceding
    // call. A body push that is neither (for example `push eax; ret`) fails
    // with the function-level frame_prologue form.
    if (structure.frame_kind == UnifiedFrameKind::Frameless) {
        for (std::size_t i = 0; i < cfg->insns.size(); ++i) {
            const InsnEffects& eff = *cfg->insns[i].effects;
            if (eff.is_push &&
                structure.push_roles[i] == UnifiedPushRole::Body &&
                call_arg_push[i] == 0) {
                return fail_at(
                    cfg->insns[i].insn, "frame_prologue",
                    "push is neither a call argument nor a callee-saved save "
                    "in a frameless function");
            }
            if (eff.is_add_esp_imm && cleanup_claimed[i] == 0) {
                return fail_at(
                    cfg->insns[i].insn, "frame_prologue",
                    "add esp is not the call-adjacent cleanup in a frameless "
                    "function");
            }
        }
    }

    for (std::size_t i = 0; i < cfg->insns.size(); ++i) {
        InsnEffects& eff = *cfg->insns[i].effects;
        if (eff.is_add_esp_imm && cleanup_claimed[i] == 0) {
            eff.role = InsnRole::Structural;
            eff.structure = StructuralKind::None;
        }
        cfg->insns[i].facts.role = eff.role;
        cfg->insns[i].facts.structure = eff.structure;
        cfg->insns[i].facts.flags = eff.flags;
    }
    *out = std::move(structure);
    return true;
}

}  // namespace

bool normalize_frontend_windows(std::span<const u8> code, guest_ea function_ea,
                                const FunctionAnalysisOptions& options,
                                FrontendWindowResult* out,
                                Diagnostic* diagnostic) {
    auto fail = [&](const char* code_name, const char* form,
                    std::string reason) {
        return union_fail_diag(
            diagnostic,
            make_union_fn_diag(code_name, form, std::move(reason),
                               function_ea));
    };
    if (out == nullptr) {
        return fail(kDiagCodeFormUnsupported, "frontend_windows",
                    "normalize_frontend_windows requires a non-null output "
                    "pointer");
    }
    if (function_ea == 0) {
        return fail(kDiagCodeFormUnsupported, "function_ea",
                    "normalize_frontend_windows requires a non-zero function "
                    "EA; 0 is the reserved null guest_fn32");
    }
    if (options.normal_ranges.empty() &&
        options.non_normal_ranges.empty()) {
        return fail(
            kDiagCodeLayoutMismatch, "gen_function_range",
            "explicit code windows are required: both normal_ranges and "
            "non_normal_ranges are empty");
    }

    // Normalize non-normal exclusion windows (begin < end, sorted, exact
    // duplicates removed; roles preserved). Overlaps are allowed; their union
    // feeds the complement.
    FrontendWindowResult result;
    result.excluded_ranges.reserve(options.non_normal_ranges.size());
    for (const EhFactsExclusion& exclusion : options.non_normal_ranges) {
        if (exclusion.begin >= exclusion.end) {
            return fail(
                kDiagCodeLayoutMismatch, "gen_function_range",
                "non-normal range [" + union_format_ea(exclusion.begin) +
                    ", " + union_format_ea(exclusion.end) +
                    ") is empty or reversed");
        }
        result.excluded_ranges.push_back(exclusion);
    }
    std::sort(result.excluded_ranges.begin(), result.excluded_ranges.end(),
              [](const EhFactsExclusion& a, const EhFactsExclusion& b) {
                  if (a.begin != b.begin) {
                      return a.begin < b.begin;
                  }
                  if (a.end != b.end) {
                      return a.end < b.end;
                  }
                  return a.kind < b.kind;
              });
    result.excluded_ranges.erase(
        std::unique(
            result.excluded_ranges.begin(), result.excluded_ranges.end(),
            [](const EhFactsExclusion& a, const EhFactsExclusion& b) {
                return a.begin == b.begin && a.end == b.end &&
                       a.kind == b.kind;
            }),
        result.excluded_ranges.end());

    if (!options.normal_ranges.empty()) {
        result.normal_windows.assign(options.normal_ranges.begin(),
                                     options.normal_ranges.end());
        std::string reason;
        if (!validate_normal_ranges(code, function_ea,
                                    result.normal_windows, &reason)) {
            return fail(kDiagCodeLayoutMismatch, "gen_function_range",
                        std::move(reason));
        }
        for (const EhFactsExclusion& exclusion : result.excluded_ranges) {
            for (const abi::CodeRange& range : result.normal_windows) {
                if (exclusion.begin < range.end &&
                    range.begin < exclusion.end) {
                    return fail(
                        kDiagCodeLayoutMismatch, "gen_function_range",
                        "non-normal range [" +
                            union_format_ea(exclusion.begin) + ", " +
                            union_format_ea(exclusion.end) +
                            ") intersects normal window [" +
                            union_format_ea(range.begin) + ", " +
                            union_format_ea(range.end) + ")");
                }
            }
        }
    } else {
        const u64 hull_end =
            static_cast<u64>(function_ea) + static_cast<u64>(code.size());
        std::vector<std::pair<u64, u64>> union_ranges;
        for (const EhFactsExclusion& exclusion : result.excluded_ranges) {
            u64 begin = exclusion.begin;
            u64 end = exclusion.end;
            if (end <= function_ea || begin >= hull_end) {
                continue;
            }
            begin = std::max<u64>(begin, function_ea);
            end = std::min<u64>(end, hull_end);
            if (begin >= end) {
                continue;
            }
            if (!union_ranges.empty() &&
                begin <= union_ranges.back().second) {
                union_ranges.back().second =
                    std::max(union_ranges.back().second, end);
            } else {
                union_ranges.emplace_back(begin, end);
            }
        }
        for (const auto& [begin, end] : union_ranges) {
            if (begin <= function_ea && function_ea < end) {
                return fail(
                    kDiagCodeLayoutMismatch, "gen_function_range",
                    "non-normal ranges cover the function entry " +
                        union_format_ea(function_ea));
            }
        }
        u64 cursor = function_ea;
        for (const auto& [begin, end] : union_ranges) {
            if (cursor < begin) {
                result.normal_windows.push_back(abi::CodeRange{
                    static_cast<guest_ea>(cursor),
                    static_cast<guest_ea>(begin), 0,
                    abi::RangeRole::NormalBody});
            }
            cursor = std::max(cursor, end);
        }
        if (cursor < hull_end) {
            result.normal_windows.push_back(abi::CodeRange{
                static_cast<guest_ea>(cursor),
                static_cast<guest_ea>(hull_end), 0,
                abi::RangeRole::NormalBody});
        }
        if (result.normal_windows.empty()) {
            return fail(
                kDiagCodeLayoutMismatch, "gen_function_range",
                "no normal code window remains after subtracting the "
                "non-normal ranges");
        }
        std::string reason;
        if (!validate_normal_ranges(code, function_ea,
                                    result.normal_windows, &reason)) {
            return fail(kDiagCodeLayoutMismatch, "gen_function_range",
                        std::move(reason));
        }
    }
    *out = std::move(result);
    return true;
}

bool validate_instruction(const DecodedInsn& insn, ValidatedInsn* out,
                          Diagnostic* diagnostic, std::string module,
                          std::optional<guest_ea> fn_ea) {
    auto fail = [&](const char* code, std::string reason) {
        return union_fail_diag(
            diagnostic,
            make_union_insn_diag(insn, code, "gen_instruction",
                                 std::move(reason), fn_ea, module));
    };
    if (out == nullptr) {
        return fail(kDiagCodeFormUnsupported,
                    "validate_instruction requires a non-null output pointer");
    }
    InsnEffects effects;
    const char* code = kDiagCodeFormUnsupported;
    std::string reason;
    if (!classify_union_instruction_impl(insn, &effects, &code, &reason)) {
        return fail(code, std::move(reason));
    }
    // Legacy-form defaults for standalone callers (not authoritative for the
    // unified analyzer, whose structure pass rewrites roles).
    if (effects.is_push) {
        effects.role = InsnRole::Structural;
        if (effects.push_reg && effects.push_reg_index == Gpr32::Ebp) {
            effects.structure = StructuralKind::PushEbp;
        } else if (effects.push_reg &&
                   union_is_callee_saved(
                       static_cast<u8>(effects.push_reg_index))) {
            effects.structure = StructuralKind::PushCalleeSaved;
        } else {
            effects.structure = StructuralKind::PushCallArg;
        }
    } else if (effects.is_pop) {
        effects.role = InsnRole::Structural;
        if (effects.pop_reg_index == Gpr32::Ebp) {
            effects.structure = StructuralKind::PopEbp;
        } else if (union_is_callee_saved(
                       static_cast<u8>(effects.pop_reg_index))) {
            effects.structure = StructuralKind::PopCalleeSaved;
        } else {
            effects.structure = StructuralKind::None;
        }
    } else if (effects.is_call) {
        effects.role = InsnRole::Structural;
        effects.structure = effects.call_kind == CallTargetKind::Direct
                                ? StructuralKind::CallDirect
                                : StructuralKind::None;
    }
    ValidatedInsn validated;
    validated.insn = insn;
    static_cast<InsnEffects&>(validated) = std::move(effects);
    *out = std::move(validated);
    return true;
}

bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      const FunctionAnalysisOptions& options,
                      FunctionAnalysis* out, Diagnostic* diagnostic) {
    auto fail_with = [&](Diagnostic value) {
        return union_fail_diag(diagnostic, std::move(value));
    };
    auto fail_function = [&](const char* code_name, const char* form,
                             std::string reason) {
        return fail_with(make_union_fn_diag(code_name, form,
                                            std::move(reason),
                                            function_ea));
    };
    if (out == nullptr) {
        return fail_with(make_union_fn_diag(kDiagCodeFormUnsupported, "function_analysis",
                               "analyze_function requires a non-null output "
                               "pointer",
                               function_ea));
    }
    if (function_ea == 0) {
        return fail_with(make_union_fn_diag(kDiagCodeFormUnsupported, "function_ea",
                               "analyze_function requires a non-zero function "
                               "EA; 0 is the reserved null guest_fn32",
                               function_ea));
    }

    FrontendWindowResult window_result;
    Diagnostic window_diagnostic;
    if (!normalize_frontend_windows(code, function_ea, options,
                                    &window_result, &window_diagnostic)) {
        return fail_with(std::move(window_diagnostic));
    }

    FunctionAnalysis result;
    static constexpr CfgDiagnosticForms kForms{
        "gen_instruction", "gen_branch_target", "gen_branch_fallthrough",
        "gen_terminator", "gen_unreachable", "gen_function_range"};
    Diagnostic build_diagnostic;
    if (!build_cfg(code, function_ea, window_result.normal_windows,
                   &classify_union_callback, kForms, &result.cfg,
                   &build_diagnostic)) {
        return fail_with(std::move(build_diagnostic));
    }
    result.function_ea = function_ea;
    result.normal_ranges = std::move(window_result.normal_windows);
    result.excluded_ranges = std::move(window_result.excluded_ranges);

    FunctionStructure structure;
    Diagnostic structure_diagnostic;
    if (!recognize_function_structure(&result.cfg, function_ea, &structure,
                                      &structure_diagnostic)) {
        return fail_with(std::move(structure_diagnostic));
    }

    result.insns.reserve(result.cfg.insns.size());
    for (const CfgInsn& entry : result.cfg.insns) {
        if (!entry.effects.has_value()) {
            return fail_function(kDiagCodeFormUnsupported, "insn_effects",
                                 "CFG instruction has no classified effects");
        }
        ValidatedInsn validated;
        validated.insn = entry.insn;
        static_cast<InsnEffects&>(validated) = *entry.effects;
        result.insns.push_back(std::move(validated));
    }

    const std::size_t prologue_last = structure.prologue_last_index;
    const bool is_eh_frame =
        structure.frame_kind == UnifiedFrameKind::EhFrame;
    const char* frame_prologue_form =
        is_eh_frame ? "eh_frame_prologue" : "frame_prologue";
    const char* frame_epilogue_form =
        is_eh_frame ? "eh_frame_epilogue" : "frame_epilogue";

    struct LastSource {
        ReturnSourceKind kind = ReturnSourceKind::Incoming;
        guest_ea ea = 0;
    };
    struct SaveEntry {
        bool is_save = false;
        u8 reg = 0;
        bool operator==(const SaveEntry& other) const {
            return is_save == other.is_save && reg == other.reg;
        }
    };
    struct State {
        std::array<u8, 8> defined{};
        // F2a: per-byte caller-saved clobber state (ECX/EDX after a call).
        // Kept separate from `defined` so F2a does not change existing
        // ordinary-read/return_defs behavior; F2b consumes this for
        // ordinary-read rejection.
        std::array<u8, 8> clobbered{};
        std::array<u8, 8> explicit_written{};
        std::array<LastSource, 8> last_source{};
        std::array<u8, 8> restored{};
        std::vector<SaveEntry> save_stack;
        std::map<std::int32_t, u8> local_defined;
        std::map<std::int32_t, u8> arg_written;
        FlagsMask flags_defined = 0;
        bool frame_pushed = false;
        bool frame_ready = false;
        bool frame_popped = false;
        bool restore_seen = false;
    };
    auto map_get = [](const std::map<std::int32_t, u8>& values,
                      std::int32_t key) -> u8 {
        const auto found = values.find(key);
        return found == values.end() ? 0 : found->second;
    };
    auto same_state = [](const State& a, const State& b) {
        if (a.defined != b.defined || a.clobbered != b.clobbered ||
            a.explicit_written != b.explicit_written ||
            a.restored != b.restored || a.save_stack != b.save_stack ||
            a.local_defined != b.local_defined ||
            a.arg_written != b.arg_written ||
            a.flags_defined != b.flags_defined ||
            a.frame_pushed != b.frame_pushed ||
            a.frame_ready != b.frame_ready ||
            a.frame_popped != b.frame_popped ||
            a.restore_seen != b.restore_seen) {
            return false;
        }
        for (std::size_t i = 0; i < 8; ++i) {
            if (a.last_source[i].kind != b.last_source[i].kind ||
                a.last_source[i].ea != b.last_source[i].ea) {
                return false;
            }
        }
        return true;
    };
    auto meet_state = [&](const State& a, const State& b, State* merged) {
        if (a.save_stack != b.save_stack ||
            a.frame_pushed != b.frame_pushed ||
            a.frame_ready != b.frame_ready ||
            a.frame_popped != b.frame_popped ||
            a.restore_seen != b.restore_seen) {
            return false;
        }
        State result_state;
        for (std::size_t i = 0; i < 8; ++i) {
            result_state.defined[i] =
                static_cast<u8>(a.defined[i] & b.defined[i]);
            // Any path that may have executed a call clobbers the byte on the
            // merged path (conservative OR).
            result_state.clobbered[i] =
                static_cast<u8>(a.clobbered[i] | b.clobbered[i]);
            result_state.explicit_written[i] =
                static_cast<u8>(a.explicit_written[i] | b.explicit_written[i]);
            result_state.restored[i] =
                static_cast<u8>(a.restored[i] & b.restored[i]);
            if (a.last_source[i].kind == b.last_source[i].kind &&
                a.last_source[i].ea == b.last_source[i].ea) {
                result_state.last_source[i] = a.last_source[i];
            } else {
                result_state.last_source[i].kind = ReturnSourceKind::Mixed;
                result_state.last_source[i].ea = 0;
            }
        }
        result_state.save_stack = a.save_stack;
        result_state.frame_pushed = a.frame_pushed;
        result_state.frame_ready = a.frame_ready;
        result_state.frame_popped = a.frame_popped;
        result_state.restore_seen = a.restore_seen;
        result_state.flags_defined = a.flags_defined & b.flags_defined;
        {
            std::vector<std::int32_t> keys;
            for (const auto& [key, mask] : a.local_defined) {
                (void)mask;
                keys.push_back(key);
            }
            for (const auto& [key, mask] : b.local_defined) {
                (void)mask;
                keys.push_back(key);
            }
            std::sort(keys.begin(), keys.end());
            keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
            for (std::int32_t key : keys) {
                result_state.local_defined[key] = static_cast<u8>(
                    map_get(a.local_defined, key) &
                    map_get(b.local_defined, key));
            }
        }
        {
            std::vector<std::int32_t> keys;
            for (const auto& [key, mask] : a.arg_written) {
                (void)mask;
                keys.push_back(key);
            }
            for (const auto& [key, mask] : b.arg_written) {
                (void)mask;
                keys.push_back(key);
            }
            std::sort(keys.begin(), keys.end());
            keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
            for (std::int32_t key : keys) {
                result_state.arg_written[key] = static_cast<u8>(
                    map_get(a.arg_written, key) |
                    map_get(b.arg_written, key));
            }
        }
        *merged = std::move(result_state);
        return true;
    };

    // Linear prologue seed (design §3.3): standard/EH push slots and explicit
    // local stores become local definedness seeds; save/temp pushes enter the
    // save stack; prologue flags are applied; save-push reads are not value
    // uses (temp/bother reads are ordinary reads).
    State initial;
    std::array<bool, 8> prologue_live_in{};
    std::vector<InsnDefinednessFact> insn_definedness(result.insns.size());
    std::vector<u8> insn_recorded(result.insns.size(), 0);
    abi::RegSet prologue_setup_writes;
    std::int32_t esp_disp = 0;
    {
        auto fail_prologue = [&](const ValidatedInsn& validated,
                                 std::string reason) {
            return fail_with(make_union_insn_diag(validated.insn,
                                     kDiagCodeFormUnsupported,
                                     frame_prologue_form, std::move(reason),
                                     function_ea));
        };
        for (std::size_t index = 0;
             structure.has_prologue && index <= prologue_last &&
             index < result.insns.size();
             ++index) {
            const ValidatedInsn& validated = result.insns[index];
            const InsnEffects& eff = validated;
            InsnDefinednessFact& fact = insn_definedness[index];
            fact.ea = validated.insn.ea;
            fact.gpr_defined_before = initial.defined;
            fact.flags_defined_before = initial.flags_defined;
            fact.flags_read = eff.flags.read & kUnionTrackedFlags;
            fact.flags_missing = fact.flags_read & ~initial.flags_defined;
            fact.gpr_reads.clear();
            fact.local_accesses.clear();
            fact.after_restore_uses.clear();
            insn_recorded[index] = 1;

            if (index == structure.entry_push_index) {
                if (eff.is_push && eff.push_reg &&
                    eff.push_reg_index == Gpr32::Ebp) {
                    initial.local_defined[0] =
                        static_cast<u8>(initial.local_defined[0] | 0x0Fu);
                }
            } else if (index >= 2) {
                if (eff.is_sub_esp_imm) {
                    const std::int32_t delta = static_cast<std::int32_t>(
                        static_cast<u32>(validated.insn.operands[1].imm));
                    esp_disp -= delta;
                } else if (eff.is_add_esp_imm) {
                    const std::int32_t delta = static_cast<std::int32_t>(
                        static_cast<u32>(validated.insn.operands[1].imm));
                    esp_disp += delta;
                } else if (eff.is_push) {
                    const std::int32_t disp = esp_disp - 4;
                    initial.local_defined[disp] = static_cast<u8>(
                        initial.local_defined[disp] | 0x0Fu);
                    esp_disp = disp;
                    if (eff.push_reg) {
                        const u8 reg = static_cast<u8>(eff.push_reg_index);
                        if (structure.push_roles[index] ==
                            UnifiedPushRole::Save) {
                            for (const SaveEntry& existing :
                                 initial.save_stack) {
                                if (existing.reg == reg) {
                                    return fail_prologue(
                                        validated,
                                        "callee-saved register is saved "
                                        "twice");
                                }
                            }
                            initial.save_stack.push_back(
                                SaveEntry{true, reg});
                        } else if (is_eh_frame &&
                                   structure.push_roles[index] ==
                                       UnifiedPushRole::Temp) {
                            initial.save_stack.push_back(
                                SaveEntry{false, reg});
                        }
                    }
                }
            }
            // Explicit prologue local stores seed the local definedness map
            // (GS cookie store [ebp-0x14] and any other real local store).
            if (eff.mem.has_value() && !eff.is_lea) {
                const ValidatedMemAccess& mem = *eff.mem;
                if (mem.kind == ValidatedMemKind::StackLocal) {
                    const u8 local_mask = union_local_mask(mem.width_bits);
                    const u8 before =
                        map_get(initial.local_defined, mem.disp);
                    LocalAccessDefinednessFact local;
                    local.ebp_disp = mem.disp;
                    local.width_bits = mem.width_bits;
                    local.read = mem.read;
                    local.write = mem.write;
                    local.defined_before_mask = before;
                    local.missing_mask =
                        mem.read
                            ? static_cast<u8>(local_mask & ~before)
                            : 0;
                    fact.local_accesses.push_back(local);
                    if (mem.write) {
                        initial.local_defined[mem.disp] =
                            static_cast<u8>(
                                initial.local_defined[mem.disp] | local_mask);
                    }
                } else if (mem.kind == ValidatedMemKind::StackArg &&
                           mem.write) {
                    initial.arg_written[mem.disp] =
                        static_cast<u8>(initial.arg_written[mem.disp] | 0x0F);
                }
            }
            for (const ValidatedRegEffect& effect : eff.regs) {
                const u8 gpr = static_cast<u8>(effect.gpr);
                if (gpr >= 8) {
                    return fail_prologue(validated,
                                         "register effect names an invalid "
                                         "GPR");
                }
                const u8 mask =
                    union_reg_mask(effect.width_bits, effect.byte_offset);
                const bool save_push_read =
                    eff.is_push &&
                    structure.push_roles[index] == UnifiedPushRole::Save &&
                    effect.read && eff.push_reg &&
                    gpr == static_cast<u8>(eff.push_reg_index);
                if (effect.read && !save_push_read && gpr != 4 && gpr != 5) {
                    if ((initial.defined[gpr] & mask) != mask) {
                        prologue_live_in[gpr] = true;
                    }
                    const std::optional<abi::Reg> reg =
                        union_value_reg(gpr);
                    if (reg.has_value()) {
                        GprReadDefinednessFact read;
                        read.reg = *reg;
                        read.width_bits = effect.width_bits;
                        read.byte_offset = effect.byte_offset;
                        read.missing_mask = static_cast<u8>(
                            mask & ~initial.defined[gpr]);
                        fact.gpr_reads.push_back(read);
                    }
                }
                if (effect.write) {
                    if (gpr == 4 || gpr == 5) {
                        return fail_prologue(validated,
                                             "structural register write in "
                                             "the prologue");
                    }
                    initial.defined[gpr] =
                        static_cast<u8>(initial.defined[gpr] | mask);
                    initial.last_source[gpr] =
                        LastSource{ReturnSourceKind::PrologueSetup,
                                   validated.insn.ea};
                    const std::optional<abi::Reg> reg = union_value_reg(gpr);
                    if (reg.has_value()) {
                        prologue_setup_writes.add(*reg);
                    }
                }
            }
            initial.flags_defined |= eff.flags.written & kUnionTrackedFlags;
            initial.flags_defined &=
                ~(eff.flags.undefined & kUnionTrackedFlags);
        }
        // Frameless entry starts with frame_ready=true but no frame pushed or
        // popped and no epilogue; the prologue seed loop above ran zero times.
        initial.frame_pushed = structure.has_prologue;
        initial.frame_ready = true;
    }

    auto process_block =
        [&](const CfgBlock& block, State state,
            std::array<bool, 8>* live_in,
            std::vector<StackArgRead>* stack_arg_reads,
            std::array<std::vector<guest_ea>, 8>* restore_eas,
            Diagnostic* error,
            std::vector<InsnDefinednessFact>* recorded_facts,
            std::vector<u8>* recorded_flags) -> std::optional<State> {
        auto fail_at = [&](const ValidatedInsn& validated, const char* form,
                           std::string reason) {
            if (error != nullptr) {
                *error = make_union_insn_diag(
                    validated.insn, kDiagCodeFormUnsupported, form,
                    std::move(reason), function_ea);
            }
            return std::nullopt;
        };
        for (std::size_t idx : block.insn_indices) {
            if (structure.has_prologue && idx <= prologue_last) {
                continue;
            }
            const ValidatedInsn& validated = result.insns[idx];
            const InsnEffects& eff = validated;
            const DecodedInsn& insn = validated.insn;
            const bool is_ret = eff.structure == StructuralKind::Ret ||
                                eff.structure == StructuralKind::RetImm;
            InsnDefinednessFact* definedness =
                recorded_facts != nullptr ? &(*recorded_facts)[idx] : nullptr;
            if (definedness != nullptr) {
                definedness->ea = insn.ea;
                definedness->gpr_defined_before = state.defined;
                definedness->gpr_clobbered_before = state.clobbered;
                definedness->flags_defined_before = state.flags_defined;
                definedness->gpr_reads.clear();
                definedness->flags_read = eff.flags.read & kUnionTrackedFlags;
                definedness->flags_missing =
                    definedness->flags_read & ~state.flags_defined;
                definedness->local_accesses.clear();
                definedness->after_restore_uses.clear();
                if (recorded_flags != nullptr) {
                    (*recorded_flags)[idx] = 1;
                }
            }
            auto record_after_restore = [&](u8 index, bool write,
                                            u8 byte_offset, u8 width_bits) {
                if (definedness == nullptr) {
                    return;
                }
                const std::optional<abi::Reg> reg = union_value_reg(index);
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
            auto record_read = [&](u8 index, u8 byte_offset,
                                   u8 width_bits, u8 mask) {
                if (definedness != nullptr) {
                    const std::optional<abi::Reg> reg =
                        union_value_reg(index);
                    if (reg.has_value()) {
                        GprReadDefinednessFact fact;
                        fact.reg = *reg;
                        fact.width_bits = width_bits;
                        fact.byte_offset = byte_offset;
                        fact.missing_mask = static_cast<u8>(
                            mask & ~state.defined[index]);
                        fact.clobbered_mask = static_cast<u8>(
                            mask & state.clobbered[index]);
                        definedness->gpr_reads.push_back(fact);
                    }
                }
                if (state.restored[index] != 0) {
                    record_after_restore(index, false, byte_offset,
                                         width_bits);
                }
                // A byte that is missing only because an earlier call
                // clobbered it is not entry live-in evidence (F2a; F2b uses
                // the recorded clobbered mask for ordinary-read rejection).
                if (live_in != nullptr) {
                    const u8 missing = static_cast<u8>(
                        mask & ~state.defined[index]);
                    const u8 missing_not_clobbered = static_cast<u8>(
                        missing & ~state.clobbered[index]);
                    if (missing_not_clobbered != 0) {
                        (*live_in)[index] = true;
                    }
                }
            };
            auto apply_reg_effects = [&]() -> bool {
                for (const ValidatedRegEffect& effect : eff.regs) {
                    const u8 index = static_cast<u8>(effect.gpr);
                    if (index >= 8) {
                        (void)fail_at(validated, frame_epilogue_form,
                                       "register effect names an invalid GPR");
                        return false;
                    }
                    const u8 mask =
                        union_reg_mask(effect.width_bits,
                                       effect.byte_offset);
                    if (effect.read) {
                        const bool save_push =
                            eff.is_push && eff.push_reg &&
                            structure.push_roles[idx] ==
                                UnifiedPushRole::Save &&
                            index ==
                                static_cast<u8>(eff.push_reg_index);
                        if (!save_push && index != 4 && index != 5) {
                            record_read(index, effect.byte_offset,
                                        effect.width_bits, mask);
                        }
                    }
                    if (effect.write) {
                        if (index == 4 || index == 5) {
                            (void)fail_at(validated, frame_epilogue_form,
                                           "structural register write in the body");
                            return false;
                        }
                        if (state.restored[index] != 0) {
                            record_after_restore(index, true,
                                                 effect.byte_offset,
                                                 effect.width_bits);
                        }
                        state.defined[index] =
                            static_cast<u8>(state.defined[index] | mask);
                        // An explicit write of the needed bytes makes them
                        // non-clobbered again (partial writes clear only the
                        // written bytes).
                        state.clobbered[index] = static_cast<u8>(
                            state.clobbered[index] & ~mask);
                        state.explicit_written[index] =
                            static_cast<u8>(state.explicit_written[index] |
                                            mask);
                        state.last_source[index] =
                            LastSource{ReturnSourceKind::Explicit, insn.ea};
                    }
                }
                return true;
            };

            // Frame epilogue ordering (standard EBP: pop ebp may directly
            // follow the body or follow mov esp,ebp; EH: mov esp,ebp; pop ebp;
            // ret is required).
            if (state.frame_popped && !is_ret) {
                return fail_at(validated, frame_epilogue_form,
                               "only ret may follow pop ebp");
            }
            if (state.restore_seen && !state.frame_popped &&
                !(eff.is_pop && eff.pop_reg_index == Gpr32::Ebp)) {
                return fail_at(validated, frame_epilogue_form,
                               "only pop ebp may follow mov esp,ebp");
            }
            // `leave` is the single equivalent epilogue instruction of a
            // standard EBP frame (mov esp,ebp; pop ebp in one opcode). It is
            // not a register effect: setting restore_seen/frame_popped is the
            // only dataflow transition, and the existing frame_popped guard
            // above then allows only ret to follow. EH, frameless, unrestored
            // saves and repeated epilogues fail closed here.
            if (eff.structure == StructuralKind::Leave) {
                if (structure.frame_kind != UnifiedFrameKind::StandardEbp) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        is_eh_frame
                            ? "leave is not part of the EH mov esp,ebp; "
                              "pop ebp; ret epilogue"
                            : "leave is only accepted in the standard EBP "
                              "frame epilogue");
                }
                if (!state.frame_ready || state.frame_popped ||
                    state.restore_seen) {
                    return fail_at(validated, frame_epilogue_form,
                                   "leave appears outside the standard EBP "
                                   "epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(validated, frame_epilogue_form,
                                   "leave appears before all callee-saved "
                                   "registers are restored");
                }
                state.restore_seen = true;
                state.frame_popped = true;
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }

            if (is_ret) {
                const bool frameless =
                    structure.frame_kind ==
                        UnifiedFrameKind::FramelessNoStack ||
                    structure.frame_kind == UnifiedFrameKind::Frameless;
                // A frameless function (no-stack leaf or restricted frameless
                // frame) has no frame/ret tail to pop, but still requires
                // frame_ready and no unrestored saves.
                if (!state.frame_ready ||
                    (!frameless &&
                     (!state.frame_popped ||
                      (is_eh_frame && !state.restore_seen)))) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        is_eh_frame
                            ? "ret appears outside the mov esp,ebp; pop ebp; "
                              "ret epilogue"
                            : frameless
                                  ? "ret appears before the frameless leaf "
                                    "frame is established"
                                  : "ret appears outside the standard EBP "
                                    "epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        is_eh_frame
                            ? "ret with unrestored prologue save/temp items"
                            : "ret with unrestored callee-saved saves");
                }
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            if (eff.is_mov_esp_ebp) {
                if (structure.frame_kind == UnifiedFrameKind::Frameless) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        "mov esp,ebp is not part of a frameless function");
                }
                if (!state.frame_ready || state.frame_popped ||
                    state.restore_seen) {
                    return fail_at(validated, frame_epilogue_form,
                                   "mov esp,ebp appears outside the epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        is_eh_frame
                            ? "mov esp,ebp appears before all prologue "
                              "save/temp items are restored"
                            : "mov esp,ebp appears before all "
                              "callee-saved registers are restored");
                }
                state.restore_seen = true;
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            if (eff.is_pop && eff.pop_reg_index == Gpr32::Ebp) {
                if (structure.frame_kind == UnifiedFrameKind::Frameless) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        "pop ebp is not part of a frameless function");
                }
                if (!state.frame_ready || state.frame_popped ||
                    (is_eh_frame && !state.restore_seen)) {
                    return fail_at(validated, frame_epilogue_form,
                                   "pop ebp appears outside the epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        is_eh_frame
                            ? "pop ebp appears before all prologue "
                              "save/temp items are restored"
                            : "pop ebp appears before all callee-saved "
                              "registers are restored");
                }
                state.frame_popped = true;
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            if (eff.is_pop) {
                if (!state.frame_ready || state.frame_popped) {
                    return fail_at(validated, frame_epilogue_form,
                                   "callee-saved restore appears outside the "
                                   "frame body");
                }
                const u8 target = static_cast<u8>(eff.pop_reg_index);
                if (target == 4 || target == 5) {
                    return fail_at(validated, frame_epilogue_form,
                                   "pop target is not a value GPR");
                }
                if (structure.frame_kind == UnifiedFrameKind::Frameless &&
                    !union_is_callee_saved(target)) {
                    return fail_at(
                        validated, frame_epilogue_form,
                        "frameless pop must restore a callee-saved register");
                }
                bool handled = false;
                if (!state.save_stack.empty()) {
                    const SaveEntry top = state.save_stack.back();
                    if (top.is_save && top.reg == target) {
                        state.save_stack.pop_back();
                        state.defined[target] = 0x0F;
                        state.clobbered[target] = 0;
                        state.last_source[target] =
                            LastSource{ReturnSourceKind::Incoming, 0};
                        state.restored[target] = 1;
                        if (restore_eas != nullptr) {
                            (*restore_eas)[target].push_back(insn.ea);
                        }
                        handled = true;
                    } else if (!top.is_save) {
                        state.save_stack.pop_back();
                        if (state.restored[target] != 0) {
                            record_after_restore(target, true, 0, 32);
                        }
                        state.defined[target] = 0x0F;
                        state.clobbered[target] = 0;
                        state.explicit_written[target] =
                            static_cast<u8>(state.explicit_written[target] |
                                            0x0F);
                        state.last_source[target] =
                            LastSource{ReturnSourceKind::Explicit, insn.ea};
                        handled = true;
                    }
                }
                if (!handled) {
                    if (structure.frame_kind ==
                        UnifiedFrameKind::Frameless) {
                        // A frameless pop must match the save stack top; it
                        // never falls back to an ordinary value pop.
                        return fail_at(
                            validated, frame_epilogue_form,
                            "frameless pop does not match the saved register "
                            "order");
                    }
                    // An ordinary value pop after a restore is a post-restore
                    // write use (review L): record it for generation
                    // validation before applying the explicit write.
                    if (state.restored[target] != 0) {
                        record_after_restore(target, true, 0, 32);
                    }
                    state.defined[target] = 0x0F;
                    state.clobbered[target] = 0;
                    state.explicit_written[target] =
                        static_cast<u8>(state.explicit_written[target] |
                                        0x0F);
                    state.last_source[target] =
                        LastSource{ReturnSourceKind::Explicit, insn.ea};
                }
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            if (eff.is_mov_ebp_esp) {
                return fail_at(validated, frame_prologue_form,
                               "mov ebp,esp appears outside the prologue");
            }
            if (eff.is_push && eff.push_reg &&
                eff.push_reg_index == Gpr32::Ebp) {
                return fail_at(validated, frame_prologue_form,
                               "push ebp appears outside the prologue");
            }
            if (eff.is_fs0) {
                const bool allowed_eh_epilogue =
                    is_eh_frame && idx < structure.body_eh_epilogue_fs0.size() &&
                    structure.body_eh_epilogue_fs0[idx] != 0;
                if (!allowed_eh_epilogue) {
                    return fail_at(
                        validated, "frame_body_fs0",
                        is_eh_frame
                            ? "fs:[0] appears outside the EH prologue/node "
                              "registration and its node-restore epilogue pair"
                            : "fs:[0] appears outside an EH frame node in "
                              "the standard EBP frame body");
                }
            }
            if (!state.frame_ready) {
                return fail_at(validated, frame_prologue_form,
                               "instruction appears before the frame is "
                               "established");
            }

            if (eff.is_sub_esp_imm || eff.is_add_esp_imm) {
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            if (eff.is_call) {
                if (!apply_reg_effects()) {
                    return std::nullopt;
                }
                for (u8 gpr : {static_cast<u8>(Gpr32::Eax),
                               static_cast<u8>(Gpr32::Ecx),
                               static_cast<u8>(Gpr32::Edx)}) {
                    state.defined[gpr] = 0x0F;
                    state.last_source[gpr] =
                        LastSource{ReturnSourceKind::CallResult, insn.ea};
                }
                // F2a clobber facts (not a `defined` change): ECX/EDX are
                // caller-saved clobbers and cannot be used as call Reg
                // arguments until an explicit write/restore of the needed
                // bytes. EAX is the modeled return, not a clobber.
                state.clobbered[static_cast<u8>(Gpr32::Ecx)] = 0x0F;
                state.clobbered[static_cast<u8>(Gpr32::Edx)] = 0x0F;
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            auto record_stack_arg_mem = [&](const ValidatedMemAccess& mem) {
                if (mem.read && stack_arg_reads != nullptr) {
                    // WORKAROUND: fixed 8-bit (sub-slot) stack-argument reads
                    // are recorded as the 4-byte stack slot they name, so ABI
                    // inference's plain 32-bit stack-argument contract (and
                    // the existing 32-bit behavior) stays unchanged.
                    const u8 stack_slot_width_bits = 32;
                    bool duplicate = false;
                    for (const StackArgRead& existing : *stack_arg_reads) {
                        if (existing.ebp_relative &&
                            existing.ebp_disp ==
                                static_cast<u32>(mem.disp) &&
                            existing.width_bits == stack_slot_width_bits) {
                            duplicate = true;
                            break;
                        }
                    }
                    if (!duplicate) {
                        StackArgRead read;
                        read.address = 0;
                        read.width_bits = stack_slot_width_bits;
                        read.written_before_read =
                            (map_get(state.arg_written, mem.disp) & 0x0F) ==
                            0x0F;
                        read.byval_copy = false;
                        read.object_field = false;
                        read.ebp_relative = true;
                        read.ebp_disp = static_cast<u32>(mem.disp);
                        stack_arg_reads->push_back(read);
                    }
                }
                if (mem.write) {
                    state.arg_written[mem.disp] = static_cast<u8>(
                        state.arg_written[mem.disp] | 0x0F);
                }
            };
            if (eff.is_lea || eff.is_push) {
                if (!apply_reg_effects()) {
                    return std::nullopt;
                }
                if (eff.is_push && eff.mem.has_value() &&
                    eff.mem->kind == ValidatedMemKind::StackArg) {
                    record_stack_arg_mem(*eff.mem);
                }
                if (eff.is_push && eff.push_reg &&
                    structure.push_roles[idx] == UnifiedPushRole::Save) {
                    const u8 saved_reg =
                        static_cast<u8>(eff.push_reg_index);
                    for (const SaveEntry& existing : state.save_stack) {
                        if (existing.is_save && existing.reg == saved_reg) {
                            (void)fail_at(validated, frame_epilogue_form,
                                          "callee-saved register is saved "
                                          "twice");
                            return std::nullopt;
                        }
                    }
                    state.save_stack.push_back(SaveEntry{true, saved_reg});
                }
                state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
                state.flags_defined &=
                    ~(eff.flags.undefined & kUnionTrackedFlags);
                continue;
            }
            if (!apply_reg_effects()) {
                return std::nullopt;
            }
            if (eff.mem.has_value()) {
                const ValidatedMemAccess& mem = *eff.mem;
                const u8 mask = union_local_mask(mem.width_bits);
                if (mem.kind == ValidatedMemKind::StackLocal) {
                    const u8 before =
                        map_get(state.local_defined, mem.disp);
                    if (definedness != nullptr) {
                        LocalAccessDefinednessFact fact;
                        fact.ebp_disp = mem.disp;
                        fact.width_bits = mem.width_bits;
                        fact.read = mem.read;
                        fact.write = mem.write;
                        fact.defined_before_mask = before;
                        fact.missing_mask =
                            mem.read
                                ? static_cast<u8>(mask & ~before)
                                : 0;
                        definedness->local_accesses.push_back(fact);
                    }
                    if (mem.write) {
                        state.local_defined[mem.disp] = static_cast<u8>(
                            state.local_defined[mem.disp] | mask);
                    }
                } else if (mem.kind == ValidatedMemKind::StackArg) {
                    record_stack_arg_mem(mem);
                }
            }
            state.flags_defined |= eff.flags.written & kUnionTrackedFlags;
            state.flags_defined &=
                ~(eff.flags.undefined & kUnionTrackedFlags);
        }
        return state;
    };

    std::vector<std::optional<State>> in_states(result.cfg.blocks.size());
    if (result.cfg.entry_block >= in_states.size()) {
        return fail_function(kDiagCodeFormUnsupported, "cfg_entry",
                             "CFG entry block is out of range");
    }
    in_states[result.cfg.entry_block] = initial;
    std::vector<std::size_t> worklist{result.cfg.entry_block};
    std::vector<bool> queued(result.cfg.blocks.size(), false);
    queued[result.cfg.entry_block] = true;
    std::size_t iterations = 0;
    while (!worklist.empty()) {
        if (++iterations > 100000) {
            return fail_function(kDiagCodeFormUnsupported, "cfg_dataflow",
                                 "unified CFG dataflow did not converge");
        }
        const std::size_t block_index = worklist.back();
        worklist.pop_back();
        queued[block_index] = false;
        Diagnostic error;
        const std::optional<State> out_state = process_block(
            result.cfg.blocks[block_index], *in_states[block_index], nullptr,
            nullptr, nullptr, &error, nullptr, nullptr);
        if (!out_state.has_value()) {
            return fail_with(std::move(error));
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
                    return fail_function(kDiagCodeFormUnsupported,
                        "cfg_join",
                        "CFG paths join with different frame/callee-saved "
                        "state at " +
                            union_format_ea(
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

    std::array<bool, 8> live_in = prologue_live_in;
    std::vector<StackArgRead> stack_arg_reads;
    std::array<std::vector<guest_ea>, 8> restore_eas;
    std::map<guest_ea, State> ret_states;
    for (std::size_t block_index = 0; block_index < result.cfg.blocks.size();
         ++block_index) {
        if (!in_states[block_index].has_value()) {
            return fail_function(kDiagCodeFormUnsupported, "cfg_state",
                                 "reachable block has no dataflow state at " +
                                     union_format_ea(
                                         result.cfg.blocks[block_index].begin));
        }
        Diagnostic error;
        const std::optional<State> out_state = process_block(
            result.cfg.blocks[block_index], *in_states[block_index], &live_in,
            &stack_arg_reads, &restore_eas, &error, &insn_definedness,
            &insn_recorded);
        if (!out_state.has_value()) {
            return fail_with(std::move(error));
        }
        const CfgBlock& block = result.cfg.blocks[block_index];
        if (block.insn_indices.empty()) {
            continue;
        }
        const std::size_t last_index = block.insn_indices.back();
        const InsnEffects& last_eff =
            *result.cfg.insns[last_index].effects;
        const bool tail_jmp_block =
            result.cfg.insns[last_index].insn.op == Op::Jmp &&
            block.successors.empty();
        if (last_eff.structure == StructuralKind::Ret ||
            last_eff.structure == StructuralKind::RetImm || tail_jmp_block) {
            ret_states[result.cfg.insns[last_index].insn.ea] = *out_state;
        }
    }
    for (std::size_t i = 0; i < insn_recorded.size(); ++i) {
        if (insn_recorded[i] == 0) {
            return fail_function(kDiagCodeFormUnsupported,
                "insn_definedness",
                "CFG instruction at " +
                    union_format_ea(result.insns[i].insn.ea) +
                    " has no definedness fact");
        }
    }
    std::vector<NormalReturn> normal_returns =
        collect_normal_returns(result.cfg);
    if (normal_returns.empty() || ret_states.empty()) {
        return fail_function(kDiagCodeFormUnsupported, "normal_returns",
                             "the unified function table requires at least "
                             "one normal return");
    }

    // A save can only leave a dangling callee-saved register on a normal
    // return if its block can reach one. Mark normal-return blocks (ret/ret
    // imm/tail-jump) and propagate backwards to a fixed point over the CFG,
    // then map each save EA to its block. Saves that cannot reach a normal
    // return and have no matching restore may be omitted from the interface
    // facts; anything reachable must still be restored.
    std::vector<bool> block_reaches_normal_return(result.cfg.blocks.size(),
                                                  false);
    for (std::size_t block_index = 0; block_index < result.cfg.blocks.size();
         ++block_index) {
        const CfgBlock& block = result.cfg.blocks[block_index];
        if (block.insn_indices.empty()) {
            continue;
        }
        const guest_ea last_ea =
            result.cfg.insns[block.insn_indices.back()].insn.ea;
        for (const NormalReturn& normal_return : normal_returns) {
            if (normal_return.ea == last_ea) {
                block_reaches_normal_return[block_index] = true;
                break;
            }
        }
    }
    bool reachability_changed = true;
    while (reachability_changed) {
        reachability_changed = false;
        for (std::size_t block_index = 0;
             block_index < result.cfg.blocks.size(); ++block_index) {
            if (block_reaches_normal_return[block_index]) {
                continue;
            }
            for (std::size_t successor :
                 result.cfg.blocks[block_index].successors) {
                if (successor < block_reaches_normal_return.size() &&
                    block_reaches_normal_return[successor]) {
                    block_reaches_normal_return[block_index] = true;
                    reachability_changed = true;
                    break;
                }
            }
        }
    }
    std::map<guest_ea, bool> save_ea_reaches_normal_return;
    for (std::size_t block_index = 0; block_index < result.cfg.blocks.size();
         ++block_index) {
        const CfgBlock& block = result.cfg.blocks[block_index];
        for (std::size_t insn_index : block.insn_indices) {
            save_ea_reaches_normal_return[result.cfg.insns[insn_index].insn.ea] =
                block_reaches_normal_return[block_index];
        }
    }

    FunctionFacts facts;
    facts.stack_base_model =
        (structure.frame_kind == UnifiedFrameKind::FramelessNoStack ||
         structure.frame_kind == UnifiedFrameKind::Frameless)
            ? StackBaseModel::NoStackAccess
            : StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    facts.eh_region.normal_code_windows = result.normal_ranges;
    facts.eh_region.excluded_ranges = result.excluded_ranges;

    abi::RegSet saved_regs;
    for (const UnifiedPrologueSaved& saved : structure.saved) {
        const std::optional<abi::Reg> reg =
            union_value_reg(static_cast<u8>(saved.reg));
        if (!reg.has_value()) {
            return fail_function(kDiagCodeFormUnsupported,
                                 frame_prologue_form,
                                 "saved prologue register is not a value GPR");
        }
        SavedRestored restored;
        restored.reg = *reg;
        restored.save_ea = saved.save_ea;
        std::vector<guest_ea>& sites =
            restore_eas[static_cast<u8>(saved.reg)];
        std::sort(sites.begin(), sites.end());
        sites.erase(std::unique(sites.begin(), sites.end()), sites.end());
        if (sites.empty()) {
            const auto reachable =
                save_ea_reaches_normal_return.find(saved.save_ea);
            const bool reaches_normal_return =
                reachable == save_ea_reaches_normal_return.end() ||
                reachable->second;
            if (!reaches_normal_return) {
                continue;
            }
            return fail_function(kDiagCodeFormUnsupported, frame_epilogue_form,
                "callee-saved register " +
                    std::string(detail::gpr32_name(
                        static_cast<u8>(saved.reg))) +
                    " is saved at " + union_format_ea(saved.save_ea) +
                    " but never restored on a path to a normal return");
        }
        restored.restore_eas = sites;
        facts.saved_restored.push_back(std::move(restored));
        saved_regs.add(*reg);
    }
    facts.local_slots.clear();
    {
        auto find_local = [&](std::int32_t disp)
            -> std::optional<std::size_t> {
            for (std::size_t i = 0; i < facts.local_slots.size(); ++i) {
                if (facts.local_slots[i].ebp_disp == disp) {
                    return i;
                }
            }
            return std::nullopt;
        };
        for (const ValidatedInsn& validated : result.insns) {
            if (!validated.mem.has_value() || validated.is_lea ||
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
                facts.local_slots.push_back(fact);
            } else if (width > facts.local_slots[*existing].width_bits) {
                facts.local_slots[*existing].width_bits = width;
            }
        }
    }
    facts.stack_arg_reads = stack_arg_reads;
    facts.prologue_setup_writes = prologue_setup_writes;

    for (std::size_t insn_index = 0; insn_index < result.insns.size();
         ++insn_index) {
        const ValidatedInsn& validated = result.insns[insn_index];
        const InsnEffects& eff = validated;
        const DecodedInsn& insn = validated.insn;
        facts.flags_read |= eff.flags.read;
        facts.flags_written |= eff.flags.written;
        facts.flags_undefined |= eff.flags.undefined;
        if (insn.op == Op::Jmp || insn.op == Op::Jcc) {
            BranchFact branch;
            branch.ea = insn.ea;
            branch.target = insn.branch_target.value_or(0);
            branch.conditional = insn.op == Op::Jcc;
            branch.condition = insn.cond;
            facts.branches.push_back(branch);
        }
        if (eff.mem.has_value() && !eff.is_lea && !eff.is_fs0 &&
            !eff.is_call) {
            const ValidatedMemAccess& mem = *eff.mem;
            if (mem.kind == ValidatedMemKind::General ||
                mem.kind == ValidatedMemKind::Absolute) {
                const abi::Reg base =
                    mem.has_base
                        ? union_any_reg(static_cast<u8>(mem.base))
                        : abi::Reg::NONE;
                const abi::Reg index =
                    mem.has_index
                        ? union_any_reg(static_cast<u8>(mem.index))
                        : abi::Reg::NONE;
                const u32 disp = static_cast<u32>(mem.disp);
                if (mem.read) {
                    MemoryRead read;
                    read.ea = insn.ea;
                    read.base = base;
                    read.disp = disp;
                    read.width_bits = mem.width_bits;
                    read.has_index = mem.has_index;
                    read.index = index;
                    read.scale = mem.has_index ? mem.scale : 1;
                    facts.memory_reads.push_back(read);
                }
                if (mem.write) {
                    MemoryWrite write;
                    write.ea = insn.ea;
                    write.base = base;
                    write.disp = disp;
                    write.width_bits = mem.width_bits;
                    write.has_index = mem.has_index;
                    write.index = index;
                    write.scale = mem.has_index ? mem.scale : 1;
                    facts.memory_writes.push_back(write);
                }
            }
        }
        auto add_frame_fact = [&](const ValidatedMemAccess& mem,
                                  FrameAccessKind kind) {
            FrameAccessFact access;
            access.source_ea = insn.ea;
            access.kind = kind;
            access.base = abi::Reg::EBP;
            access.disp = mem.disp;
            access.has_index = mem.has_index;
            if (mem.has_index) {
                access.index = union_any_reg(static_cast<u8>(mem.index));
                access.scale = mem.scale;
            } else {
                access.index = abi::Reg::NONE;
                access.scale = 1;
            }
            access.width_bits = mem.width_bits;
            if (mem.has_index) {
                access.resolution = FrameAccessResolution::DynamicUnresolved;
                access.dynamic_address = true;
                access.fail_closed = true;
                access.has_envelope = false;
            } else {
                access.resolution = FrameAccessResolution::Fixed;
                access.dynamic_address = false;
                access.fail_closed = false;
                access.has_envelope = false;
            }
            access.stack_arg =
                !mem.has_index && mem.width_bits == 32 && mem.disp >= 8 &&
                ((mem.disp - 8) % 4) == 0;
            access.esp_value_known = false;
            access.esp_value_disp = 0;
            facts.frame_accesses.push_back(std::move(access));
        };
        if (eff.mem.has_value()) {
            const ValidatedMemAccess& mem = *eff.mem;
            if (mem.has_base &&
                mem.base == Gpr32::Ebp &&
                !eff.is_fs0 && !eff.is_call) {
                FrameAccessKind kind = FrameAccessKind::Read;
                if (eff.is_lea) {
                    kind = FrameAccessKind::AddressFormed;
                } else if (eff.is_mov_mem_ebp_esp) {
                    kind = FrameAccessKind::EspCapture;
                } else if (mem.read && mem.write) {
                    kind = FrameAccessKind::ReadModifyWrite;
                } else if (mem.write) {
                    kind = FrameAccessKind::Write;
                } else {
                    kind = FrameAccessKind::Read;
                }
                add_frame_fact(mem, kind);
            }
        }
        if (eff.is_call && eff.call_target_mem.has_value() &&
            eff.call_target_mem->has_base &&
            eff.call_target_mem->base == Gpr32::Ebp) {
            add_frame_fact(*eff.call_target_mem, FrameAccessKind::Read);
        }
        if (eff.is_lea && eff.mem.has_value()) {
            const ValidatedMemAccess& mem = *eff.mem;
            LeaFact lea;
            lea.site_ea = insn.ea;
            lea.dst = union_any_reg(static_cast<u8>(eff.lea_dst));
            lea.has_base = mem.has_base;
            if (mem.has_base) {
                lea.base = union_any_reg(static_cast<u8>(mem.base));
            }
            lea.has_index = mem.has_index;
            if (mem.has_index) {
                lea.index = union_any_reg(static_cast<u8>(mem.index));
                lea.scale = mem.scale;
            } else {
                lea.scale = 1;
            }
            lea.disp = mem.disp;
            lea.ebp_relative = mem.has_base && mem.base == Gpr32::Ebp;
            lea.stack_arg =
                lea.ebp_relative && !mem.has_index && mem.width_bits == 32 &&
                mem.disp >= 8 && ((mem.disp - 8) % 4) == 0;
            lea.ebp_disp = lea.ebp_relative ? mem.disp : 0;
            facts.lea_facts.push_back(lea);
            if (lea.ebp_relative) {
                FrameLocalAlias* alias = nullptr;
                for (FrameLocalAlias& existing : facts.frame_local_aliases) {
                    if (existing.ebp_disp == lea.ebp_disp &&
                        existing.has_index == lea.has_index &&
                        existing.index == lea.index &&
                        existing.scale == lea.scale &&
                        existing.stack_arg == lea.stack_arg) {
                        alias = &existing;
                        break;
                    }
                }
                if (alias == nullptr) {
                    FrameLocalAlias created;
                    created.ebp_disp = lea.ebp_disp;
                    created.has_index = lea.has_index;
                    created.index = lea.index;
                    created.scale = lea.scale;
                    created.stack_arg = lea.stack_arg;
                    facts.frame_local_aliases.push_back(created);
                    alias = &facts.frame_local_aliases.back();
                }
                if (alias->lea_eas.empty() ||
                    alias->lea_eas.back() != insn.ea) {
                    alias->lea_eas.push_back(insn.ea);
                }
            }
        }
        if (eff.is_fs0) {
            SegmentAccessFact access;
            access.site_ea = insn.ea;
            access.segment = SegmentAccessFact::Segment::Fs;
            access.access = eff.fs0_read
                                ? SegmentAccessFact::Access::Read
                                : SegmentAccessFact::Access::Write;
            access.offset = 0;
            access.width_bits = 32;
            access.reg =
                union_any_reg(static_cast<u8>(eff.fs0_reg));
            access.eh_node = is_eh_frame && insn_index <= prologue_last;
            facts.segment_accesses.push_back(access);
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
    facts.call_sites = structure.call_sites;
    facts.normal_returns = normal_returns;

    for (std::size_t i = 0; i < 8; ++i) {
        const std::optional<abi::Reg> reg =
            union_value_reg(static_cast<u8>(i));
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[i]) {
            facts.entry_live_in.add(*reg);
        }
    }
    bool have_return = false;
    std::array<u8, 8> ret_explicit_union{};
    std::array<bool, 8> ret_defined_intersection{};
    for (const auto& [ea, state] : ret_states) {
        (void)ea;
        for (std::size_t i = 0; i < 8; ++i) {
            ret_explicit_union[i] = static_cast<u8>(
                ret_explicit_union[i] | state.explicit_written[i]);
            const bool fully = (state.defined[i] & 0x0F) == 0x0F;
            if (!have_return) {
                ret_defined_intersection[i] = fully;
            } else {
                ret_defined_intersection[i] =
                    static_cast<bool>(ret_defined_intersection[i] && fully);
            }
        }
        have_return = true;
    }
    for (std::size_t i = 0; i < 8; ++i) {
        const std::optional<abi::Reg> reg =
            union_value_reg(static_cast<u8>(i));
        if (!reg.has_value()) {
            continue;
        }
        if (ret_explicit_union[i] != 0 && !saved_regs.contains(*reg)) {
            facts.exit_writes.add(*reg);
        }
        if (ret_defined_intersection[i] && !saved_regs.contains(*reg)) {
            facts.return_defs.add(*reg);
        }
    }

    static constexpr u8 kReturnRegs[6] = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi)};
    for (const NormalReturn& normal_return : normal_returns) {
        const auto found = ret_states.find(normal_return.ea);
        if (found == ret_states.end()) {
            return fail_function(kDiagCodeFormUnsupported, "normal_returns",
                                 "no dataflow state recorded for normal "
                                 "return at " +
                                     union_format_ea(normal_return.ea));
        }
        const State& state = found->second;
        for (u8 gpr : kReturnRegs) {
            const std::optional<abi::Reg> reg = union_value_reg(gpr);
            if (!reg.has_value()) {
                continue;
            }
            ReturnOutputFact output;
            output.ret_ea = normal_return.ea;
            output.reg = *reg;
            output.source = state.last_source[gpr].kind;
            output.source_ea = state.last_source[gpr].ea;
            output.fully_defined =
                (state.defined[gpr] & 0x0F) == 0x0F;
            facts.return_outputs.push_back(output);
        }
    }
    facts.insn_definedness = std::move(insn_definedness);
    facts.eh_region.has_eh_frame_prologue = is_eh_frame;
    facts.eh_region.prologue = structure.eh_prologue;
    facts.eh_region.normal_code_windows = result.normal_ranges;
    facts.eh_region.excluded_ranges = result.excluded_ranges;
    result.facts = std::move(facts);
    *out = std::move(result);
    return true;
}

bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      std::span<const abi::CodeRange> normal_ranges,
                      FunctionAnalysis* out, Diagnostic* diagnostic) {
    if (out == nullptr || function_ea == 0) {
        FunctionAnalysisOptions options;
        options.normal_ranges = normal_ranges;
        return analyze_function(code, function_ea, options, out, diagnostic);
    }
    if (code.empty()) {
        Diagnostic value = make_union_fn_diag(
            kDiagCodeDecodeError, "decode_error",
            "empty guest code range produced no instruction", function_ea);
        return union_fail_diag(diagnostic, std::move(value));
    }
    FunctionAnalysisOptions options;
    options.normal_ranges = normal_ranges;
    return analyze_function(code, function_ea, options, out, diagnostic);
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
