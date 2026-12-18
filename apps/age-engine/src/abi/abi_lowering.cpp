// Module 02: shared guest ABI data -> host signature lowering (P1).
#include "abi/abi_lowering.h"

#include <utility>

namespace age::engine::abi {
namespace {

constexpr const char* kLoweringForm = "abi_lowering";

bool fail(AbiLoweringError* error, const char* code, std::string reason) {
    if (error != nullptr) {
        error->code = code;
        error->form = kLoweringForm;
        error->reason = std::move(reason);
    }
    return false;
}

bool host_type_for_value_class(AbiClass cls, u32 size, HostValueType* out) {
    switch (cls) {
        case AbiClass::I32:
            if (size != 4) {
                return false;
            }
            *out = HostValueType::U32;
            return true;
        case AbiClass::I64:
            if (size != 8) {
                return false;
            }
            *out = HostValueType::U64;
            return true;
        case AbiClass::F32:
            if (size != 4) {
                return false;
            }
            *out = HostValueType::F32;
            return true;
        case AbiClass::F64:
            if (size != 8) {
                return false;
            }
            *out = HostValueType::F64;
            return true;
        default:
            return false;
    }
}

}  // namespace

bool lower_guest_abi(const GuestAbi& abi, const HostAbiContract& contract,
                     HostSignature* out, AbiLoweringError* error) {
    if (out == nullptr) {
        return fail(error, "abi.null_output",
                    "lower_guest_abi requires a non-null output pointer");
    }
    if (abi.arg_area_mode != ArgAreaMode::Direct) {
        return fail(error, "abi.arg_area_mode",
                    "host lowering supports only ArgAreaMode::Direct");
    }
    if (abi.params_count != abi.params.size()) {
        return fail(error, "abi.params_count",
                    "GuestAbi.params_count does not match params.size()");
    }

    HostSignature signature;
    // cleanup/ret_imm are guest call/stack metadata: the host signature has no
    // guest stack, so they contribute no host parameter or return. Callers
    // that need cleanup read GuestAbi.cleanup directly.
    switch (abi.ret.kind) {
        case RetKind::Void:
            signature.ret = HostValueType::Void;
            break;
        case RetKind::I32:
            if (abi.ret.value_cls != AbiClass::I32 ||
                abi.ret.width_bits != 32) {
                return fail(error, "abi.ret_class",
                            "RetKind::I32 requires AbiClass::I32 with "
                            "width_bits=32");
            }
            signature.ret = HostValueType::U32;
            break;
        case RetKind::I64:
            if (abi.ret.value_cls != AbiClass::I64 ||
                abi.ret.width_bits != 64) {
                return fail(error, "abi.ret_class",
                            "RetKind::I64 requires AbiClass::I64 with "
                            "width_bits=64");
            }
            signature.ret = HostValueType::U64;
            break;
        case RetKind::F32:
            if (abi.ret.value_cls != AbiClass::F32 ||
                abi.ret.width_bits != 32) {
                return fail(error, "abi.ret_class",
                            "RetKind::F32 requires AbiClass::F32 with "
                            "width_bits=32");
            }
            signature.ret = HostValueType::F32;
            break;
        case RetKind::F64:
            if (abi.ret.value_cls != AbiClass::F64 ||
                abi.ret.width_bits != 64) {
                return fail(error, "abi.ret_class",
                            "RetKind::F64 requires AbiClass::F64 with "
                            "width_bits=64");
            }
            signature.ret = HostValueType::F64;
            break;
        default:
            return fail(error, "abi.ret_kind",
                        "unsupported GuestAbi return kind for host lowering");
    }

    HostParam base;
    base.type = contract.base_type;
    base.name = "base";
    base.origin = HostParam::Origin::Base;
    base.guest_param_index = 0;
    signature.params.push_back(std::move(base));

    std::size_t next_arg_index = 0;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& param = abi.params[i];
        if (param.index != i) {
            return fail(error, "abi.param_index",
                        "GuestParam.index does not match its vector position");
        }

        HostValueType type = HostValueType::U32;
        switch (param.loc.kind) {
            case Location::Kind::Stack:
            case Location::Kind::Reg:
                if (!host_type_for_value_class(param.cls, param.size,
                                               &type)) {
                    return fail(error, "abi.param_class",
                                "unsupported parameter value class/size");
                }
                break;
            case Location::Kind::RegPair:
                // x86 32-bit pair for an I64 value: high half in reg_hi.
                if (param.cls != AbiClass::I64 || param.size != 8 ||
                    param.loc.reg != Reg::EAX ||
                    param.loc.reg_hi != Reg::EDX) {
                    return fail(error, "abi.param_location",
                                "RegPair parameter must be I64 size 8 in "
                                "EDX:EAX (reg=EAX, reg_hi=EDX)");
                }
                type = HostValueType::U64;
                break;
            default:
                return fail(error, "abi.param_location",
                            "unsupported parameter location for host "
                            "lowering");
        }

        HostParam host;
        host.type = type;
        host.guest_param_index = param.index;
        if (param.is_this) {
            host.name = "this_ptr";
            host.origin = HostParam::Origin::This;
        } else {
            host.name = "a" + std::to_string(next_arg_index++);
            host.origin = HostParam::Origin::Param;
        }
        signature.params.push_back(std::move(host));
    }

    *out = std::move(signature);
    return true;
}

const char* host_value_type_text(HostValueType type) {
    switch (type) {
        case HostValueType::Void: return "void";
        case HostValueType::U32: return "u32";
        case HostValueType::U64: return "u64";
        case HostValueType::F32: return "float";
        case HostValueType::F64: return "double";
        case HostValueType::Ptr: return "std::uint8_t*";
    }
    return "void";
}

std::string host_signature_text(const std::string& fn_name,
                                const HostSignature& signature) {
    std::string text = host_value_type_text(signature.ret);
    text += " ";
    text += fn_name;
    text += "(";
    for (std::size_t i = 0; i < signature.params.size(); ++i) {
        if (i != 0) {
            text += ", ";
        }
        text += host_value_type_text(signature.params[i].type);
        text += " ";
        text += signature.params[i].name;
    }
    text += ")";
    return text;
}

}  // namespace age::engine::abi
