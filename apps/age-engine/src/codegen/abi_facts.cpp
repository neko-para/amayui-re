// Module 03 slice S1b: V1 straight-line leaf AbiFacts machine-fact analysis.
//
// See abi_facts.h for the analyzed subset, the closed instruction table, the
// entry_live_in/exit_writes semantics, diagnostics, and failure/output
// semantics.
#include "codegen/abi_facts.h"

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

// Design 03 §5.1 spelling (same string as leaf_codegen.h's
// kDiagCodeLayoutMismatch); kept local so this facts analyzer does not depend
// on the S1a codegen header.
inline constexpr const char* kFactsCodeLayoutMismatch = "gen.layout_mismatch";

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

Diagnostic make_diagnostic(std::string code, std::string form,
                           std::string reason, guest_ea fn_ea,
                           std::optional<guest_ea> insn_ea,
                           std::optional<std::string> mnemonic) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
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

std::optional<abi::Reg> abi_reg_for_gpr32(u8 index) {
    switch (index) {
        case static_cast<u8>(Gpr32::Eax): return abi::Reg::EAX;
        case static_cast<u8>(Gpr32::Ecx): return abi::Reg::ECX;
        case static_cast<u8>(Gpr32::Edx): return abi::Reg::EDX;
        case static_cast<u8>(Gpr32::Ebx): return abi::Reg::EBX;
        case static_cast<u8>(Gpr32::Esi): return abi::Reg::ESI;
        case static_cast<u8>(Gpr32::Edi): return abi::Reg::EDI;
        default:
            // ESP/EBP are structural registers; this analyzer never records
            // them as value facts.
            return std::nullopt;
    }
}

bool is_value_gpr32(const Operand& operand, u8* index) {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 || operand.reg.index >= 8) {
        return false;
    }
    if (operand.reg.index == static_cast<u8>(Gpr32::Esp) ||
        operand.reg.index == static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    *index = operand.reg.index;
    return true;
}

bool is_allowed_value_op(Op op) {
    switch (op) {
        case Op::Mov:
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
            return true;
        default:
            return false;
    }
}

// xor r,r and sub r,r with the same non-ESP/EBP 32-bit GPR are zeroing
// idioms: the result does not depend on the old register value. They read no
// register (design 02 §2.4.3 treats xor r,r as not an input) and only write
// the destination. Different-register xor/sub are ordinary read-modify-write.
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

}  // namespace

bool analyze_leaf_facts(std::span<const u8> code, guest_ea code_base,
                        guest_ea function_ea, AbiFacts* out,
                        Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            "analyze_leaf_facts requires a non-null output "
                            "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                "V1 leaf facts require a non-zero function EA; 0 is the "
                "reserved null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                "V1 leaf facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
                    " function_ea=" + format_ea(function_ea),
                function_ea, std::nullopt, std::nullopt));
    }

    if (code.empty()) {
        // Empty guest code is a decode failure (EmptyInput); produce the same
        // shared diagnostic shape as every other decode failure.
        DecodeResult decoded = decode_instruction(code, function_ea);
        if (decoded.error.has_value()) {
            return fail(diagnostic, diagnostic_from_decode_error(
                                        *decoded.error, {}, function_ea));
        }
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeDecodeError, "facts_code",
                                    "empty guest code range produced no "
                                    "instruction",
                                    function_ea, function_ea, std::nullopt));
    }

    // Only assign *out after the whole interval has been analyzed cleanly; the
    // local result is the "no partial facts" staging area.
    AbiFacts result;
    result.scope = AbiFactsScope::V1StraightLineLeaf;

    // Straight-line register dataflow. `written` is the set of GPRs defined by
    // this function so far; entry_live_in is the set read before any write.
    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};
    bool saw_ret = false;
    // Any structural frame form means this slice did NOT analyze the frame
    // (no 03 frame analysis / 05 FramePlan). A bare ret is not a frame form.
    bool saw_frame_structure = false;
    std::size_t offset = 0;

    while (offset < code.size()) {
        const guest_ea insn_ea = function_ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            return fail(diagnostic, diagnostic_from_decode_error(
                                        *decoded.error, {}, function_ea));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "facts_instruction",
                    "decoder returned an invalid instruction length",
                    function_ea, insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        }

        ClassifyResult classified = classify_v1(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code, std::move(form), std::move(reason), function_ea,
                    insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        // Structural forms are skipped; they contribute no GPR value facts
        // (ESP/EBP are deliberately not in entry_live_in/exit_writes).
        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::PopEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::SubEspImm:
                    saw_frame_structure = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (offset + insn.length != code.size()) {
                        const std::size_t trailing =
                            code.size() - (offset + insn.length);
                        return fail_at(
                            kDiagCodeFormUnsupported, "ret_trailing_bytes",
                            "ret at " + format_ea(insn.ea) + " leaves " +
                                std::to_string(trailing) +
                                " trailing byte(s) at " +
                                format_ea(insn.ea +
                                          static_cast<guest_ea>(insn.length)) +
                                "; the V1 facts range must end at ret");
                    }
                    NormalReturn normal_return;
                    normal_return.ea = insn.ea;
                    normal_return.ret_imm_bytes =
                        facts.structure == StructuralKind::RetImm
                            ? static_cast<u16>(insn.operands[0].imm & 0xFFFFu)
                            : 0;
                    normal_return.tail_jump = false;
                    result.normal_returns.push_back(normal_return);
                    offset += insn.length;
                    saw_ret = true;
                    continue;
                }
                case StructuralKind::None:
                default:
                    return fail_at(kDiagCodeFormUnsupported, "facts_structure",
                                   "structural form is outside the S1b V1 "
                                   "facts table");
            }
        }

        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "instruction role is outside the S1b V1 facts "
                           "table");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (!is_allowed_value_op(insn.op)) {
            std::string form = "facts_op";
            if (!insn.mnemonic.empty()) {
                form += ":" + insn.mnemonic;
            }
            return fail_at(
                kDiagCodeFormUnsupported, std::move(form),
                "instruction is outside the S1b AbiFacts V1 table (only "
                "nop/structural frame forms, 32-bit GPR mov, and 32-bit GPR "
                "add/sub/and/or/xor are accepted; cmp/test, branches/calls, "
                "memory, narrow/wide, x87/SSE/MMX, rep/lock/segment prefixes "
                "are rejected)");
        }

        if (insn.operand_count != 2) {
            return fail_at(kDiagCodeFormUnsupported, "facts_operand",
                           "V1 value form requires exactly two operands");
        }

        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];

        // Read a non-frame 32-bit GPR: record it as entry_live_in only if it
        // has not been written yet on this straight-line path.
        auto read_gpr = [&](const Operand& operand) -> bool {
            u8 index = 0;
            if (!is_value_gpr32(operand, &index)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "facts_operand",
                    "V1 value source must be a 32-bit non-ESP/EBP GPR");
            }
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };

        // Write a non-frame 32-bit GPR. Any such GPR is allowed here (this is
        // analysis, not the codegen leaf's EAX/ECX/EDX write restriction).
        auto write_gpr = [&](const Operand& operand) -> bool {
            u8 index = 0;
            if (!is_value_gpr32(operand, &index)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "facts_operand",
                    "V1 value destination must be a 32-bit non-ESP/EBP GPR");
            }
            written[index] = true;
            return true;
        };

        if (insn.op == Op::Mov) {
            if (src.kind == OperandKind::Imm) {
                // No source register read.
            } else if (src.kind == OperandKind::Reg) {
                if (!read_gpr(src)) {
                    return false;
                }
            } else {
                return fail_at(kDiagCodeFormUnsupported, "facts_mov",
                               "V1 facts mov accepts only r32,r32 and "
                               "r32,imm; memory and other operand kinds are "
                               "rejected");
            }
            if (!write_gpr(dst)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        // xor r,r / sub r,r are zeroing idioms and read neither operand;
        // only the destination write is recorded. Every other
        // add/sub/and/or/xor form is read-modify-write: read the destination
        // before the source and before marking it written.
        if (is_zeroing_idiom(insn, dst, src)) {
            if (!write_gpr(dst)) {
                return false;
            }
            offset += insn.length;
            continue;
        }
        if (!read_gpr(dst)) {
            return false;
        }
        if (src.kind == OperandKind::Imm) {
            // No source register read.
        } else if (src.kind == OperandKind::Reg) {
            if (!read_gpr(src)) {
                return false;
            }
        } else {
            return fail_at(kDiagCodeFormUnsupported, "facts_arithmetic",
                           "V1 facts arithmetic accepts only r32,r32 and "
                           "r32,imm; memory operands are rejected");
        }
        if (!write_gpr(dst)) {
            return false;
        }
        offset += insn.length;
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V1 facts analysis found no ret within the code "
                            "range",
                            function_ea, std::nullopt, std::nullopt));
    }

    // A pure value/nop + ret leaf has no explicit memory access and no frame
    // form. If any structural frame form was seen, this slice has not analyzed
    // the frame (no 03 frame analysis / 05 FramePlan), so report Unknown.
    result.stack_base_model = saw_frame_structure
                                  ? StackBaseModel::Unknown
                                  : StackBaseModel::NoStackAccess;
    result.frame_unknown = saw_frame_structure;

    for (u8 index = 0; index < 8; ++index) {
        const std::optional<abi::Reg> reg = abi_reg_for_gpr32(index);
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[index]) {
            result.entry_live_in.add(*reg);
        }
        if (written[index]) {
            result.exit_writes.add(*reg);
        }
    }

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen
