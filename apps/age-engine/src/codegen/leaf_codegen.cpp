// Module 03 slice S1a: V1 leaf function (caller-supplied ABI) -> SSA low-level C++.
//
// See leaf_codegen.h for the closed instruction table, ABI/range requirements,
// diagnostics, and failure/output semantics.
#include "codegen/leaf_codegen.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/classify.h"
#include "codegen/decode.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::kUnknownAbi;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;

constexpr std::size_t kGprCount = 8;

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

std::string format_u32_literal(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08xu", static_cast<unsigned>(value));
    return buffer;
}

const char* gpr32_name(u8 index) {
    static constexpr const char* kNames[kGprCount] = {
        "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI",
    };
    return index < kGprCount ? kNames[index] : "?";
}

bool is_leaf_writable_gpr(u8 index) {
    return index == static_cast<u8>(Gpr32::Eax) ||
           index == static_cast<u8>(Gpr32::Ecx) ||
           index == static_cast<u8>(Gpr32::Edx);
}

bool is_frame_gpr(u8 index) {
    return index == static_cast<u8>(Gpr32::Esp) ||
           index == static_cast<u8>(Gpr32::Ebp);
}

bool is_value_gpr32(const Operand& operand, u8* index) {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 || operand.reg.index >= kGprCount) {
        return false;
    }
    if (is_frame_gpr(operand.reg.index)) {
        return false;
    }
    *index = operand.reg.index;
    return true;
}

// xor r,r and sub r,r with the same non-ESP/EBP 32-bit GPR are zeroing
// idioms (design 02 §2.4.3; same predicate as abi_facts' is_zeroing_idiom).
// They read neither operand and define the destination as zero. Different
// registers (xor eax,ecx) and immediate forms remain read-modify-write.
bool is_zeroing_idiom(const DecodedInsn& insn, const Operand& dst,
                      const Operand& src) {
    if (insn.op != Op::Xor && insn.op != Op::Sub) {
        return false;
    }
    if (src.kind != OperandKind::Reg) {
        return false;
    }
    u8 dst_index = 0;
    u8 src_index = 0;
    if (!is_value_gpr32(dst, &dst_index) ||
        !is_value_gpr32(src, &src_index)) {
        return false;
    }
    return dst_index == src_index;
}

const char* ret_kind_name(RetKind kind) {
    switch (kind) {
        case RetKind::Void: return "Void";
        case RetKind::I32: return "I32";
        case RetKind::I64: return "I64";
        case RetKind::F32: return "F32";
        case RetKind::F64: return "F64";
        case RetKind::V128: return "V128";
        case RetKind::OtherRegs: return "OtherRegs";
        case RetKind::Sret: return "Sret";
    }
    return "Unknown";
}

const char* abi_class_name(AbiClass cls) {
    switch (cls) {
        case AbiClass::I32: return "I32";
        case AbiClass::I64: return "I64";
        case AbiClass::F32: return "F32";
        case AbiClass::F64: return "F64";
        case AbiClass::V128: return "V128";
        case AbiClass::ByvalAggregate: return "ByvalAggregate";
        case AbiClass::VarargBlock: return "VarargBlock";
        case AbiClass::VaListPtr: return "VaListPtr";
        case AbiClass::SretPtr: return "SretPtr";
        case AbiClass::Unknown: return "Unknown";
    }
    return "Unknown";
}

Diagnostic make_diagnostic(std::string code, std::string form,
                           std::string reason, guest_ea fn_ea,
                           std::optional<guest_ea> insn_ea,
                           std::optional<std::string> mnemonic) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.insn_ea = insn_ea;
    if (mnemonic.has_value() && !mnemonic->empty()) {
        diagnostic.mnemonic = std::move(mnemonic);
    }
    if (!form.empty()) {
        diagnostic.form = std::move(form);
    }
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

// Caller must already have a non-null `out`; on failure `*out` stays intact.
bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

// Validate the caller-supplied ABI against the V1 leaf contract. No field is ever
// inferred from the function body, name, or EA.
bool validate_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "leaf_abi";
    // ABI identity is part of the caller-supplied input, not something this slice may
    // invent. An unknown abi_id or mismatching GuestAbi.id is an incomplete
    // ABI; hand-made entries are rejected just like table-produced ones.
    if (entry.abi_id == kUnknownAbi) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires an ABI identity: FunctionEntry.abi_id "
                        "is kUnknownAbi (0)",
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.id != entry.abi_id) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires entry.abi.id == entry.abi_id; got "
                        "abi.id=" +
                            std::to_string(abi.id) + " entry.abi_id=" +
                            std::to_string(entry.abi_id),
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.params_count != 0 || !abi.params.empty()) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires a zero-parameter ABI; got params_count=" +
                            std::to_string(abi.params_count) + " with " +
                            std::to_string(abi.params.size()) +
                            " declared parameter(s)",
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.arg_area_mode != ArgAreaMode::Direct) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires ArgAreaMode::Direct; got " +
                            std::string(abi.arg_area_mode ==
                                                ArgAreaMode::InMemory
                                            ? "InMemory"
                                            : "unknown"),
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.ret.kind != RetKind::I32) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires RetKind::I32; got " +
                            std::string(ret_kind_name(abi.ret.kind)),
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.ret.value_cls != AbiClass::I32) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires ReturnDesc.value_cls == AbiClass::I32; "
                        "got " +
                            std::string(abi_class_name(abi.ret.value_cls)),
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.ret.regs != RegSet::of(Reg::EAX)) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires ReturnDesc.regs == {EAX}; got mask " +
                            format_u32_literal(abi.ret.regs.mask()),
                        fn_ea, std::nullopt, std::nullopt));
    }
    if (abi.ret.width_bits != 32) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, form,
                        "V1 leaf requires a 32-bit I32 return; got width_bits=" +
                            std::to_string(abi.ret.width_bits),
                        fn_ea, std::nullopt, std::nullopt));
    }
    return true;
}

// Validate the single NormalBody range against the supplied code slice.
bool validate_range(const FunctionEntry& entry, std::span<const u8> code,
                    guest_ea code_base, Diagnostic* diagnostic) {
    const char* form = "function_range";
    if (entry.ea == 0) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, "function_ea",
                        "V1 leaf requires a non-zero function EA; 0 is the "
                        "reserved null guest_fn32",
                        entry.ea, std::nullopt, std::nullopt));
    }
    if (entry.ranges.size() != 1) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        "V1 leaf requires FunctionEntry.ranges to contain exactly "
                        "one NormalBody range; got " +
                            std::to_string(entry.ranges.size()) + " range(s)",
                        entry.ea, std::nullopt, std::nullopt));
    }
    const CodeRange& range = entry.ranges.front();
    if (range.role != RangeRole::NormalBody) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeLayoutMismatch, form,
                                    "V1 leaf requires the single range to be "
                                    "NormalBody",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (range.begin != entry.ea) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        "V1 leaf requires range.begin == entry.ea; range.begin=" +
                            format_ea(range.begin) +
                            " entry.ea=" + format_ea(entry.ea),
                        entry.ea, std::nullopt, std::nullopt));
    }
    if (range.end < range.begin) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        "V1 leaf requires range.end >= range.begin; begin=" +
                            format_ea(range.begin) + " end=" +
                            format_ea(range.end),
                        entry.ea, std::nullopt, std::nullopt));
    }
    const u64 range_size =
        static_cast<u64>(range.end) - static_cast<u64>(range.begin);
    if (range_size != static_cast<u64>(code.size())) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        "V1 leaf requires range.end - range.begin == code.size(); "
                        "range size=" +
                            std::to_string(range_size) + " code.size()=" +
                            std::to_string(code.size()),
                        entry.ea, std::nullopt, std::nullopt));
    }
    if (code_base != entry.ea) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, "code_base",
                        "V1 leaf requires code_base == entry.ea; code_base=" +
                            format_ea(code_base) +
                            " entry.ea=" + format_ea(entry.ea),
                        entry.ea, std::nullopt, std::nullopt));
    }
    return true;
}

}  // namespace

bool generate_leaf_function(const FunctionEntry& entry,
                            std::span<const u8> code, guest_ea code_base,
                            LeafCodegenResult* out, Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "leaf_result",
                                    "generate_leaf_function requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, diagnostic)) {
        return false;
    }
    if (!validate_abi(entry, diagnostic)) {
        return false;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    const std::string declaration = "u32 " + fn_name + "();";

    if (code.empty()) {
        // Empty guest code is a decode failure (EmptyInput); produce the same
        // shared diagnostic shape as every other decode failure.
        DecodeResult decoded = decode_instruction(code, entry.ea);
        if (decoded.error.has_value()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeDecodeError, "leaf_code",
                                    "empty guest code range produced no "
                                    "instruction",
                                    entry.ea, entry.ea, std::nullopt));
    }

    std::array<std::optional<std::string>, kGprCount> regs;
    std::vector<std::string> body_lines;
    u32 next_value = 0;

    auto emit_value = [&](std::string expression) -> std::string {
        std::string name = "v" + std::to_string(next_value++);
        body_lines.push_back("    const u32 " + name + " = " + expression + ";");
        return name;
    };

    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "leaf_instruction",
                                        "decoder returned an invalid instruction "
                                        "length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }

        ClassifyResult classified = classify_v1(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            if (value.code == kDiagCodeEspUnsupported) {
                // The V1 leaf restriction is stricter than S0a: any ESP/EBP
                // value operation is gen.form_unsupported here.
                value.code = kDiagCodeFormUnsupported;
                if (!value.form.has_value() || value.form->empty()) {
                    value.form = "leaf_frame_register";
                }
                value.reason =
                    "V1 leaf does not allow guest ESP/EBP value operations "
                    "(structure-only): " +
                    value.reason;
            }
            return fail(diagnostic, std::move(value));
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code, std::string form,
                           std::string reason) {
            return fail(diagnostic,
                        make_diagnostic(
                            code, std::move(form), std::move(reason), entry.ea,
                            insn.ea,
                            insn.mnemonic.empty()
                                ? std::nullopt
                                : std::optional<std::string>(insn.mnemonic)));
        };

        // Structural forms are skipped: there is no guest ESP/EBP state in
        // the output and no guest stack operation is emitted.
        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::PopEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::SubEspImm:
                    offset += insn.length;
                    continue;
                case StructuralKind::Ret:
                case StructuralKind::RetImm:
                    break;
                case StructuralKind::None:
                default:
                    return fail_at(kDiagCodeFormUnsupported,
                                   "leaf_structure",
                                   "structural form is outside the V1 leaf table");
            }
        } else if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "leaf_role",
                           "instruction role is outside the V1 leaf table");
        }

        if (facts.structure == StructuralKind::Ret ||
            facts.structure == StructuralKind::RetImm) {
            if (!regs[static_cast<u8>(Gpr32::Eax)].has_value()) {
                return fail_at(kDiagCodeUndefValueUse, "ret_return_value",
                               "ret at " + format_ea(insn.ea) +
                                   " reached without a defined EAX SSA value");
            }
            const u32 ret_imm =
                facts.structure == StructuralKind::RetImm
                    ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                    : 0;
            if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                return fail_at(
                    kDiagCodeLayoutMismatch, "ret_imm",
                    "ret immediate does not match ABI cleanup.ret_imm_bytes; "
                    "ret_imm=" +
                        std::to_string(ret_imm) +
                        " abi.cleanup.ret_imm_bytes=" +
                        std::to_string(entry.abi.cleanup.ret_imm_bytes));
            }
            if (offset + insn.length != code.size()) {
                const std::size_t trailing =
                    code.size() - (offset + insn.length);
                return fail_at(
                    kDiagCodeFormUnsupported, "ret_trailing_bytes",
                    "ret at " + format_ea(insn.ea) + " leaves " +
                        std::to_string(trailing) + " trailing byte(s) at " +
                        format_ea(insn.ea + static_cast<guest_ea>(insn.length)) +
                        "; the V1 leaf range must end at ret");
            }

            std::string definition;
            definition += "// guest fn " + format_ea(entry.ea) + "\n";
            definition += "u32 " + fn_name + "() {\n";
            for (const std::string& line : body_lines) {
                definition += line;
                definition += "\n";
            }
            definition +=
                "    return " + regs[static_cast<u8>(Gpr32::Eax)].value() +
                ";\n";
            definition += "}";

            LeafCodegenResult result;
            result.symbol = symbol;
            result.declaration = declaration;
            result.definition = std::move(definition);
            *out = std::move(result);
            return true;
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        auto read_value_reg = [&](const Operand& operand,
                                  std::string* value_out) -> bool {
            if (operand.kind != OperandKind::Reg ||
                operand.reg.cls != RegClass::Gpr32 ||
                operand.reg.index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_operand",
                               "V1 leaf value source must be a 32-bit GPR");
            }
            const u8 index = operand.reg.index;
            if (is_frame_gpr(index)) {
                return fail_at(kDiagCodeFormUnsupported,
                               "leaf_frame_register",
                               "V1 leaf does not allow guest ESP/EBP value "
                               "operations (structure-only)");
            }
            if (!regs[index].has_value()) {
                return fail_at(kDiagCodeUndefValueUse, "read_undef_reg",
                               "read of undefined GPR " +
                                   std::string(gpr32_name(index)) +
                                   " at " + format_ea(insn.ea) +
                                   "; all GPRs are undefined at V1 leaf entry");
            }
            *value_out = regs[index].value();
            return true;
        };

        auto require_value_dst = [&](const Operand& operand, u8* index_out) -> bool {
            if (operand.kind != OperandKind::Reg ||
                operand.reg.cls != RegClass::Gpr32 ||
                operand.reg.index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_operand",
                               "V1 leaf value destination must be a 32-bit GPR");
            }
            if (!is_leaf_writable_gpr(operand.reg.index)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "leaf_register_restriction",
                    "V1 leaf allows writes only to EAX/ECX/EDX; destination " +
                        std::string(gpr32_name(operand.reg.index)) +
                        " is outside the leaf restriction");
            }
            *index_out = operand.reg.index;
            return true;
        };

        const char* arithmetic_op = nullptr;
        switch (insn.op) {
            case Op::Add: arithmetic_op = "+"; break;
            case Op::Sub: arithmetic_op = "-"; break;
            case Op::And: arithmetic_op = "&"; break;
            case Op::Or: arithmetic_op = "|"; break;
            case Op::Xor: arithmetic_op = "^"; break;
            default: break;
        }

        if (insn.op == Op::Mov) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_mov",
                               "mov requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            std::string value_name;
            if (src.kind == OperandKind::Imm) {
                value_name =
                    emit_value(format_u32_literal(static_cast<u32>(src.imm)));
            } else if (src.kind == OperandKind::Reg) {
                std::string source_value;
                if (!read_value_reg(src, &source_value)) {
                    return false;
                }
                value_name = emit_value(std::move(source_value));
            } else {
                return fail_at(kDiagCodeFormUnsupported, "leaf_mov",
                               "V1 leaf mov accepts only r32,r32 and r32,imm; "
                               "memory and other operand kinds are rejected");
            }
            regs[dst_index] = std::move(value_name);
            offset += insn.length;
            continue;
        }

        if (arithmetic_op != nullptr) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_arithmetic",
                               "V1 leaf arithmetic requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            // xor r,r / sub r,r (same non-ESP/EBP 32-bit GPR) are zeroing
            // idioms: they read neither operand, do not require a defined
            // GPR, and write the destination to a zero SSA value. Still use
            // the V1 write restriction checked above. Flags remain unmodelled.
            if (is_zeroing_idiom(insn, insn.operands[0], insn.operands[1])) {
                regs[dst_index] = emit_value("0u");
                offset += insn.length;
                continue;
            }
            // Other arithmetic forms are read-modify-write: the destination is
            // also a source (a write restriction was reported first).
            std::string lhs_value;
            if (!read_value_reg(insn.operands[0], &lhs_value)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            std::string rhs_value;
            if (src.kind == OperandKind::Imm) {
                rhs_value = format_u32_literal(static_cast<u32>(src.imm));
            } else if (src.kind == OperandKind::Reg) {
                if (!read_value_reg(src, &rhs_value)) {
                    return false;
                }
            } else {
                return fail_at(kDiagCodeFormUnsupported, "leaf_arithmetic",
                               "V1 leaf arithmetic accepts only r32,r32 and "
                               "r32,imm; memory operands are rejected");
            }
            std::string value_name = emit_value("(" + lhs_value + " " +
                                                arithmetic_op + " " +
                                                rhs_value + ")");
            regs[dst_index] = std::move(value_name);
            offset += insn.length;
            continue;
        }

        std::string form = "leaf_op";
        if (!insn.mnemonic.empty()) {
            form += ":" + insn.mnemonic;
        }
        return fail_at(
            kDiagCodeFormUnsupported, form,
            "instruction is outside the V1 leaf table (only nop/structural "
            "frame forms, 32-bit GPR mov, and 32-bit GPR add/sub/and/or/xor "
            "are supported; branches, cmp/test, calls, memory, narrow/wide "
            "forms, x87/SSE/MMX, rep/lock/segment prefixes are rejected)");
    }

    return fail(diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "leaf_epilogue",
                                "V1 leaf function has no ret within its code "
                                "range",
                                entry.ea, std::nullopt, std::nullopt));
}

}  // namespace age::engine::codegen
