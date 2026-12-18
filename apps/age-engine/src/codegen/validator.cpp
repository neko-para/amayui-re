// Shared whole-function constraints over a built CFG / AbiFacts.
#include "codegen/validator.h"

#include <cstddef>
#include <vector>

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

}  // namespace age::engine::codegen
