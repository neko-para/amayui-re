#include "codegen/emit/emit.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace age::engine::codegen::emit {

namespace {

std::string hex8(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

struct SignatureParam {
    std::string type;
    std::string name;
};

const char* return_type_name(const abi::BodyAbiResolution* abi) {
    if (abi == nullptr) return "std::uint32_t";
    switch (abi->return_kind) {
        case abi::ReturnKind::U64: return "std::uint64_t";
        case abi::ReturnKind::Double: return "double";
        case abi::ReturnKind::Void: return "void";
        case abi::ReturnKind::U32:
        case abi::ReturnKind::Unknown:
        default: return "std::uint32_t";
    }
}

std::vector<SignatureParam> signature_params(
    const abi::BodyAbiResolution* abi) {
    std::vector<SignatureParam> params;
    if (abi == nullptr || !abi->generated) return params;
    const auto add_reg = [&](bool present, const char* name) {
        if (!present) return;
        params.push_back(SignatureParam{"std::uint32_t", name});
    };
    add_reg(abi->ecx, "ecx");
    add_reg(abi->edx, "edx");
    add_reg(abi->eax, "eax");
    add_reg(abi->ebx, "ebx");
    add_reg(abi->esi, "esi");
    add_reg(abi->edi, "edi");

    std::vector<abi::BodyStackArg> stack_params = abi->stack_params;
    if (stack_params.empty()) {
        for (const u32 offset : abi->stack_offsets) {
            abi::BodyStackArg param;
            param.stack_off = offset;
            param.ebp_disp = 8u + offset;
            param.width_bits = 32;
            stack_params.push_back(param);
        }
    }
    std::sort(stack_params.begin(), stack_params.end(),
              [](const abi::BodyStackArg& a, const abi::BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    stack_params.erase(
        std::unique(stack_params.begin(), stack_params.end(),
                    [](const abi::BodyStackArg& a,
                       const abi::BodyStackArg& b) {
                        return a.stack_off == b.stack_off;
                    }),
        stack_params.end());
    for (const abi::BodyStackArg& arg : stack_params) {
        const char* type =
            arg.width_bits > 32 ? "std::uint64_t" : "std::uint32_t";
        params.push_back(SignatureParam{
            type, "arg" + std::to_string(arg.stack_off / 4u)});
    }
    const u8 st0_count =
        abi->st0_inputs != 0
            ? abi->st0_inputs
            : (abi->st0 ? static_cast<u8>(1u) : static_cast<u8>(0u));
    for (u8 i = 0; i < st0_count; ++i) {
        params.push_back(SignatureParam{
            "double",
            "st" + std::to_string(st0_count - 1u - i)});
    }
    return params;
}

}  // namespace

std::string render_parameters(const abi::BodyAbiResolution* abi) {
    std::string text;
    const std::vector<SignatureParam> params = signature_params(abi);
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0) text += ", ";
        text += params[i].type + " " + params[i].name;
    }
    return text;
}

std::string render_signature(guest_ea ea, const abi::BodyAbiResolution* abi) {
    return std::string(return_type_name(abi)) + " guest_fn_" +
           hex8(static_cast<u32>(ea)) + "(" + render_parameters(abi) + ")";
}

std::string render_prototype(guest_ea ea,
                             const abi::BodyAbiResolution* abi) {
    return render_signature(ea, abi) + ";";
}

std::string render_signature_tag(const abi::BodyAbiResolution* abi) {
    const char* ret = "::age::runtime::dynamic_dispatch::RetTag::U32";
    if (abi != nullptr) {
        switch (abi->return_kind) {
            case abi::ReturnKind::U64:
                ret = "::age::runtime::dynamic_dispatch::RetTag::U64";
                break;
            case abi::ReturnKind::Double:
                ret = "::age::runtime::dynamic_dispatch::RetTag::Double";
                break;
            case abi::ReturnKind::Void:
                ret = "::age::runtime::dynamic_dispatch::RetTag::Void";
                break;
            case abi::ReturnKind::U32:
            case abi::ReturnKind::Unknown:
            default:
                break;
        }
    }
    std::string args;
    for (const SignatureParam& param : signature_params(abi)) {
        if (!args.empty()) args += ", ";
        if (param.type == "std::uint64_t") {
            args += "::age::runtime::dynamic_dispatch::ArgTag::U64";
        } else if (param.type == "double") {
            args += "::age::runtime::dynamic_dispatch::ArgTag::Double";
        } else {
            args += "::age::runtime::dynamic_dispatch::ArgTag::U32";
        }
    }
    return std::string("::age::runtime::dynamic_dispatch::make_signature_tag(") +
           ret + ", {" + args + "})";
}

std::string render_support_header(std::span<const ImportUse> imports) {
    std::vector<ImportUse> unique(imports.begin(), imports.end());
    std::sort(unique.begin(), unique.end(),
              [](const ImportUse& a, const ImportUse& b) {
                  if (a.slot_ea != b.slot_ea) return a.slot_ea < b.slot_ea;
                  if (a.arity != b.arity) return a.arity < b.arity;
                  if (a.shim_name != b.shim_name) {
                      return a.shim_name < b.shim_name;
                  }
                  return a.is_cdecl_varargs < b.is_cdecl_varargs;
              });
    unique.erase(std::unique(unique.begin(), unique.end(),
                             [](const ImportUse& a, const ImportUse& b) {
                                 return a.slot_ea == b.slot_ea &&
                                        a.arity == b.arity &&
                                        a.shim_name == b.shim_name &&
                                        a.is_cdecl_varargs ==
                                            b.is_cdecl_varargs;
                             }),
                 unique.end());

    std::string text;
    text += "// Generated by age_engine_body_emit_gen. Do not edit.\n";
    text += "// Empty inline stubs; safe to include repeatedly.\n";
    text += "#pragma once\n";
    text += "#include \"runtime/mmx_helpers.hpp\"\n";
    text += "#include <bit>\n";
    text += "#include <cmath>\n";
    text += "#include <cstddef>\n";
    text += "#include <cstdint>\n";
    text += "#include <type_traits>\n";
    text += "#include <utility>\n\n";
    text += "#ifdef AGE_ENGINE_USE_RUNTIME\n";
    text += "#include \"runtime/age_engine_generated_runtime.hpp\"\n";
    text += "#else\n";
    text += "namespace age::generated::rt {\n\n";
    text += "struct div_result {\n";
    text += "    std::uint32_t quotient;\n";
    text += "    std::uint32_t remainder;\n";
    text += "};\n\n";
    text += "struct cmpxchg_result {\n";
    text += "    std::uint32_t old_value;\n";
    text += "    bool exchanged;\n";
    text += "};\n\n";
    text += "struct cpuid_result {\n";
    text += "    std::uint32_t eax;\n";
    text += "    std::uint32_t ebx;\n";
    text += "    std::uint32_t ecx;\n";
    text += "    std::uint32_t edx;\n";
    text += "};\n\n";
    text += "inline std::uint8_t rd8(std::uint32_t address) {\n";
    text += "    (void)address;\n";
    text += "    return {};\n";
    text += "}\n";
    text += "inline std::uint16_t rd16(std::uint32_t address) {\n";
    text += "    (void)address;\n";
    text += "    return {};\n";
    text += "}\n";
    text += "inline std::uint32_t rd32(std::uint32_t address) {\n";
    text += "    (void)address;\n";
    text += "    return {};\n";
    text += "}\n";
    text += "inline void wr8(std::uint32_t address, std::uint32_t value) {\n";
    text += "    (void)address;\n";
    text += "    (void)value;\n";
    text += "}\n";
    text += "inline void wr16(std::uint32_t address, std::uint32_t value) {\n";
    text += "    (void)address;\n";
    text += "    (void)value;\n";
    text += "}\n";
    text += "inline void wr32(std::uint32_t address, std::uint32_t value) {\n";
    text += "    (void)address;\n";
    text += "    (void)value;\n";
    text += "}\n";
    text += "inline std::uint32_t frame_base() { return {}; }\n";
    text += "inline std::uint8_t* frame_buf_ptr(std::uint32_t) { return nullptr; }\n";
    text += "inline std::uint8_t* frame_buf_ptr_uninit(std::uint32_t) { return nullptr; }\n";
    text += "inline std::uint32_t addr32(const void* ptr) {\n";
    text += "    (void)ptr;\n";
    text += "    return {};\n";
    text += "}\n";
    text += "struct FrameScope {\n";
    text += "    explicit FrameScope(std::uint32_t frame_bytes) noexcept {\n";
    text += "        (void)frame_bytes;\n";
    text += "    }\n";
    text += "    std::uint32_t alloca_16(std::uint32_t size) noexcept {\n";
    text += "        (void)size;\n";
    text += "        return 0;\n";
    text += "    }\n";
    text += "    FrameScope(const FrameScope&) = delete;\n";
    text += "    FrameScope& operator=(const FrameScope&) = delete;\n";
    text += "    FrameScope(FrameScope&&) = delete;\n";
    text += "    FrameScope& operator=(FrameScope&&) = delete;\n";
    text += "};\n";
    text += "inline div_result udiv32(std::uint32_t hi, std::uint32_t lo,\n";
    text += "                         std::uint32_t divisor) {\n";
    text += "    (void)hi;\n";
    text += "    (void)lo;\n";
    text += "    (void)divisor;\n";
    text += "    return {};\n";
    text += "}\n";
    text += "inline div_result sdiv32(std::uint32_t hi, std::uint32_t lo,\n";
    text += "                         std::uint32_t divisor) {\n";
    text += "    (void)hi;\n";
    text += "    (void)lo;\n";
    text += "    (void)divisor;\n";
    text += "    return {};\n";
    text += "}\n";
    text += "inline void trap(std::uint32_t code) {\n";
    text += "    (void)code;\n";
    text += "}\n";
    text += "inline cpuid_result cpuid(std::uint32_t leaf) {\n";
    text += "    (void)leaf;\n";
    text += "    return {};\n";
    text += "}\n";
    // Non-runtime manual placeholder: no-op so -fsyntax-only and the body
    // emitter guard keep compiling.  The runtime branch defines the
    // [[noreturn]] loud-trap implementation instead.
    text += "inline void manual_trap(std::uint32_t func_ea, std::uint32_t spot_ea,\n";
    text += "                        const char* mnemonic, const char* reason) {\n";
    text += "    (void)func_ea;\n";
    text += "    (void)spot_ea;\n";
    text += "    (void)mnemonic;\n";
    text += "    (void)reason;\n";
    text += "}\n";
    // Non-runtime SEH/EH structured-abort placeholder: no-op so the emitted
    // body stays syntactically valid outside the runtime branch (the runtime
    // branch defines the [[noreturn]] loud-abort implementation instead).
    text += "inline void seh_unimplemented(std::uint32_t ea, const char* name) {\n";
    text += "    (void)ea;\n";
    text += "    (void)name;\n";
    text += "}\n";
    // Fixed-ABI dynamic call dispatch stub: Fn is the target function type.
    // Only the non-runtime -fsyntax-only path sees this stub; resolve_fn
    // returns nullptr and is never executed there. The runtime branch maps
    // rt::resolve_fn to age::runtime::dynamic_dispatch::resolve_fn.
    text += "template <class Fn, std::uint8_t RegMask = 0xFFu>\n";
    text += "Fn* resolve_fn(std::uint32_t target) {\n";
    text += "    (void)target;\n";
    text += "    return nullptr;\n";
    text += "}\n";

    const auto add_stub =
        [&](const std::string& ret, const std::string& name,
            const std::vector<std::pair<std::string, std::string>>& params) {
            text += "inline " + ret + " " + name + "(";
            for (std::size_t i = 0; i < params.size(); ++i) {
                if (i != 0) text += ", ";
                text += params[i].first + " " + params[i].second;
            }
            text += ") {\n";
            for (const auto& param : params) {
                text += "    (void)" + param.second + ";\n";
            }
            if (ret != "void") text += "    return {};\n";
            text += "}\n";
        };
    const std::string u32_type = "std::uint32_t";

    // frame_buf byte helpers (non-runtime stubs).  The runtime branch above
    // implements the same inline memcpy-based little-endian accessors.
    add_stub("std::uint8_t", "frame_rd8",
             {{"const std::uint8_t*", "frame"}, {"std::size_t", "off"}});
    add_stub("std::uint16_t", "frame_rd16",
             {{"const std::uint8_t*", "frame"}, {"std::size_t", "off"}});
    add_stub("std::uint32_t", "frame_rd32",
             {{"const std::uint8_t*", "frame"}, {"std::size_t", "off"}});
    add_stub("std::uint64_t", "frame_rd64",
             {{"const std::uint8_t*", "frame"}, {"std::size_t", "off"}});
    add_stub("void", "frame_wr8",
             {{"std::uint8_t*", "frame"},
              {"std::size_t", "off"},
              {"std::uint8_t", "value"}});
    add_stub("void", "frame_wr16",
             {{"std::uint8_t*", "frame"},
              {"std::size_t", "off"},
              {"std::uint16_t", "value"}});
    add_stub("void", "frame_wr32",
             {{"std::uint8_t*", "frame"},
              {"std::size_t", "off"},
              {"std::uint32_t", "value"}});
    add_stub("void", "frame_wr64",
             {{"std::uint8_t*", "frame"},
              {"std::size_t", "off"},
              {"std::uint64_t", "value"}});
    add_stub("std::size_t", "frame_indexed_offset",
             {{u32_type, "frame_bytes"},
              {u32_type, "index"},
              {"std::int32_t", "disp"},
              {u32_type, "scale"},
              {u32_type, "width_bytes"}});

    // FS/GS segment-memory helper stubs (S2c-FS). The runtime holds the FS/GS
    // base internally; generated functions carry no segment state.
    for (const char* const segment : {"fs", "gs"}) {
        for (const char* const width : {"8", "16", "32"}) {
            add_stub(u32_type, std::string(segment) + "_read" + width,
                     {{u32_type, "offset"}});
            add_stub("void", std::string(segment) + "_write" + width,
                     {{u32_type, "offset"}, {u32_type, "value"}});
        }
    }

    // Locked/atomic 32-bit guest-memory helpers. In the non-runtime branch
    // every helper is an empty stub; the runtime header implements them with
    // std::atomic_ref over the guest arena.
    add_stub(u32_type, "atomic_xadd32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub(u32_type, "atomic_xchg32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub("cmpxchg_result", "atomic_cmpxchg32",
             {{u32_type, "address"},
              {u32_type, "expected"},
              {u32_type, "desired"}});
    add_stub(u32_type, "atomic_add32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub(u32_type, "atomic_sub32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub(u32_type, "atomic_and32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub(u32_type, "atomic_or32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub(u32_type, "atomic_xor32",
             {{u32_type, "address"}, {u32_type, "value"}});
    add_stub(u32_type, "atomic_inc32", {{u32_type, "address"}});
    add_stub(u32_type, "atomic_dec32", {{u32_type, "address"}});

    for (const ImportUse& use : unique) {
        const std::string name =
            use.shim_name.empty()
                ? "shim_" + hex8(static_cast<u32>(use.slot_ea))
                : "shim_" + use.shim_name;
        if (use.is_cdecl_varargs) {
            // cdecl variadic shim (wsprintfA): fixed uint32_t prefix plus a
            // C++ variadic tail. Empty stub; any extra argument count compiles.
            text += "template <class... Args>\n";
            text += "inline std::uint32_t " + name + "(";
            for (u8 i = 0; i < use.arity; ++i) {
                if (i != 0) text += ", ";
                text += "std::uint32_t a" + std::to_string(i);
            }
            if (use.arity != 0) text += ", ";
            text += "Args... args) {\n";
            for (u8 i = 0; i < use.arity; ++i) {
                text += "    (void)a" + std::to_string(i) + ";\n";
            }
            text += "    ((void)args, ...);\n";
            text += "    return {};\n";
            text += "}\n";
        } else {
            text += "inline std::uint32_t " + name + "(";
            for (u8 i = 0; i < use.arity; ++i) {
                if (i != 0) text += ", ";
                text += "std::uint32_t a" + std::to_string(i);
            }
            text += ") {\n";
            for (u8 i = 0; i < use.arity; ++i) {
                text += "    (void)a" + std::to_string(i) + ";\n";
            }
            text += "    return {};\n";
            text += "}\n";
        }
    }
    text += "\n}  // namespace age::generated::rt\n";
    text += "#endif  // AGE_ENGINE_USE_RUNTIME\n";
    return text;
}

}  // namespace age::engine::codegen::emit
