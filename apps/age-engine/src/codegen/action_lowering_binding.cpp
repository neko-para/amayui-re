// Module 03 M1b-1b: M12 FunctionLoweringBinding builder (see the header).
#include "codegen/action_lowering_binding.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include "codegen/out_builder.h"
#include "codegen/out_model.h"

namespace age::engine::codegen {
namespace {

std::optional<u8> gpr_index_for_reg(abi::Reg reg) {
    switch (reg) {
        case abi::Reg::EAX: return static_cast<u8>(Gpr32::Eax);
        case abi::Reg::ECX: return static_cast<u8>(Gpr32::Ecx);
        case abi::Reg::EDX: return static_cast<u8>(Gpr32::Edx);
        case abi::Reg::EBX: return static_cast<u8>(Gpr32::Ebx);
        case abi::Reg::ESI: return static_cast<u8>(Gpr32::Esi);
        case abi::Reg::EDI: return static_cast<u8>(Gpr32::Edi);
        default: return std::nullopt;
    }
}

}  // namespace

bool build_function_lowering_binding(
    const abi::GuestAbi& guest_abi, const abi::HostSignature& host_signature,
    const FunctionLoweringBindingConfig& config,
    FunctionLoweringBinding* out, std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null FunctionLoweringBinding output";
        }
        return false;
    }
    FunctionLoweringBinding binding;
    binding.symbol = config.symbol;
    binding.function_name = config.function_name;
    binding.header_comments = config.header_comments;
    binding.local_registers = config.local_registers;
    binding.saved_slot_registers = config.saved_slot_registers;
    binding.local_slots = config.local_slots;
    switch (guest_abi.ret.kind) {
        case abi::RetKind::I32:
            binding.return_shape = LoweringReturnShape::I32;
            break;
        case abi::RetKind::I64:
            binding.return_shape = LoweringReturnShape::I64;
            break;
        default:
            binding.return_shape = LoweringReturnShape::Unsupported;
            break;
    }
    binding.abi_ret_imm_bytes = guest_abi.cleanup.ret_imm_bytes;
    if (!fill_function_lowering_binding(guest_abi, host_signature, &binding,
                                        error)) {
        return false;
    }
    *out = std::move(binding);
    return true;
}

bool fill_function_lowering_binding(const abi::GuestAbi& guest_abi,
                                    const abi::HostSignature& host_signature,
                                    FunctionLoweringBinding* binding,
                                    std::string* error) {
    if (binding == nullptr) {
        if (error != nullptr) {
            *error = "null FunctionLoweringBinding output";
        }
        return false;
    }
    binding->host_signature = host_signature;
    binding->reg_params.clear();
    binding->stack_args.clear();

    const std::vector<abi::GuestParam>& params = guest_abi.params;

    // Old CfgEmitter::reg_param_var: iterate GuestAbi params in order; a Reg
    // parameter maps to the first non-Base HostParam whose guest_param_index is
    // that GuestAbi position. Duplicate registers keep first-match.
    for (std::size_t i = 0; i < params.size(); ++i) {
        const abi::GuestParam& param = params[i];
        if (param.loc.kind != abi::Location::Kind::Reg) {
            continue;
        }
        const std::optional<u8> reg = gpr_index_for_reg(param.loc.reg);
        if (!reg.has_value()) {
            continue;
        }
        for (std::size_t j = 0; j < host_signature.params.size(); ++j) {
            const abi::HostParam& host_param = host_signature.params[j];
            if (host_param.origin == abi::HostParam::Origin::Base) {
                continue;
            }
            if (static_cast<std::size_t>(host_param.guest_param_index) == i) {
                RegParamBinding entry;
                entry.guest_gpr = *reg;
                entry.host_param_index = static_cast<u32>(j);
                binding->reg_params.push_back(entry);
                break;
            }
        }
    }

    // Old CfgEmitter::param_for_disp + param_expr: only a 4-byte-aligned
    // stack_off can satisfy disp >= 8 && (disp-8)%4 == 0; first GuestAbi Stack
    // param with matching stack_off wins on duplicates. The host parameter
    // position comes from out::param_var_for_guest (exact guest_param_index
    // first, then the old guest_index+1 fallback). A missing position is kept
    // as mapped=false so P7 fails with the old internal emitter error.
    for (std::size_t i = 0; i < params.size(); ++i) {
        const abi::GuestParam& param = params[i];
        if (param.loc.kind != abi::Location::Kind::Stack) {
            continue;
        }
        const u32 off = param.loc.stack_off;
        if ((off % 4u) != 0u) {
            continue;
        }
        StackArgBinding entry;
        entry.stack_disp = off + 8u;
        out::VarId var;
        out::BuilderError builder_error;
        if (out::param_var_for_guest(host_signature, i, &var,
                                     &builder_error)) {
            entry.host_param_index = var.index;
            entry.mapped = true;
        } else {
            entry.host_param_index = 0;
            entry.mapped = false;
        }
        binding->stack_args.push_back(entry);
    }
    return true;
}

}  // namespace age::engine::codegen
