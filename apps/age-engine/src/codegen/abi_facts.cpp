// Module 03 slice S1b: V1 straight-line leaf AbiFacts machine-fact analysis,
// plus the probe-only V2 simple-frame analyzer in a distinct scope.
//
// See abi_facts.h for the analyzed subsets, the closed instruction tables, the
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


namespace {

bool analyze_v2_impl(std::span<const u8> code, guest_ea code_base,
                     guest_ea function_ea, bool memory_scope, AbiFacts* out,
                     Diagnostic* diagnostic) {
    const std::string scope_name =
        memory_scope ? "V2 memory" : "V2 simple-frame";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            scope_name +
                                " facts analysis requires a non-null output "
                                "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                scope_name +
                    " facts require a non-zero function EA; 0 is the reserved "
                    "null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                scope_name + " facts require code_base == function_ea; "
                "code_base=" + format_ea(code_base) +
                    " function_ea=" + format_ea(function_ea),
                function_ea, std::nullopt, std::nullopt));
    }
    if (code.empty()) {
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

    AbiFacts result;
    result.scope = memory_scope ? AbiFactsScope::V2MemoryLeaf
                                : AbiFactsScope::V2SimpleFrameLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};
    std::array<bool, 8> known_zero{};

    bool saw_push_ebp = false;
    bool saw_frame_base = false;
    bool in_epilogue = false;
    bool saw_ret = false;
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

        ClassifyResult classified =
            memory_scope ? classify_v2_memory(insn, {}, function_ea)
                         : classify_v2_simple_frame(insn, {}, function_ea);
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

        auto read_gpr = [&](u8 index) {
            if (!written[index]) {
                live_in[index] = true;
            }
        };
        auto write_gpr = [&](u8 index) { written[index] = true; };

        auto record_stack_read = [&](const Operand& operand) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_stack_arg",
                    scope_name +
                        " stack-argument read is not a 32-bit [ebp+positive] "
                        "slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;  // no concrete guest EBP value in this slice
            read.width_bits = operand.width_bits;
            read.written_before_read = false;  // no guest stack writes allowed
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        // Standard EBP frame order is enforced here: the range must begin with
        // push ebp; mov ebp,esp and end with pop ebp; ret with no trailing
        // bytes. The classifier already rejects other structural forms.
        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_prologue",
                            scope_name +
                                " requires push ebp as the first instruction");
                    }
                    saw_push_ebp = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_prologue",
                            scope_name +
                                " requires mov ebp,esp immediately after push "
                                "ebp");
                    }
                    saw_frame_base = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_epilogue",
                            scope_name +
                                " allows exactly one pop ebp, after the body");
                    }
                    in_epilogue = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_epilogue",
                            scope_name +
                                " requires pop ebp immediately before the "
                                "return");
                    }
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
                                "; the V2 facts range must end at ret");
                    }
                    NormalReturn normal_return;
                    normal_return.ea = insn.ea;
                    normal_return.ret_imm_bytes =
                        facts.structure == StructuralKind::RetImm
                            ? static_cast<u16>(insn.operands[0].imm & 0xFFFFu)
                            : 0;
                    normal_return.tail_jump = false;
                    result.normal_returns.push_back(normal_return);
                    saw_ret = true;
                    offset += insn.length;
                    continue;
                }
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_frame_structure",
                        scope_name + " rejects this structural form");
            }
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported, "v2_frame_prologue",
                           scope_name +
                               " requires push ebp; mov ebp,esp before the "
                               "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported, "v2_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           scope_name +
                               " rejects instructions outside its facts role");
        }
        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "v2_mov",
                               scope_name + " mov requires exactly two operands");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst_index = 0;
            if (!is_value_gpr32(dst, &dst_index)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_mov",
                               scope_name +
                                   " mov destination must be a 32-bit "
                                   "non-ESP/EBP GPR");
            }
            if (src.kind == OperandKind::Reg) {
                u8 src_index = 0;
                if (!is_value_gpr32(src, &src_index)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_mov",
                                   scope_name +
                                       " mov source must be a 32-bit "
                                       "non-ESP/EBP GPR");
                }
                read_gpr(src_index);
                write_gpr(dst_index);
                known_zero[dst_index] = known_zero[src_index];
            } else if (src.kind == OperandKind::Imm) {
                write_gpr(dst_index);
                known_zero[dst_index] =
                    static_cast<u32>(src.imm) == 0u;
            } else if (src.kind == OperandKind::Mem) {
                if (v2_simple_frame_arg_slot(src, nullptr)) {
                    if (!record_stack_read(src)) {
                        return false;
                    }
                } else if (memory_scope &&
                           v2_memory_read_operand(src, nullptr)) {
                    // General 32-bit guest memory read: the base GPR is a
                    // register read, never a stack argument.
                    read_gpr(src.mem.base.index);
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_mov",
                        memory_scope
                            ? "V2 memory mov accepts only r32,r32, r32,imm, "
                              "r32,[ebp+positive] stack-argument reads and "
                              "r32,[base+disp] guest memory reads"
                            : "V2 mov accepts only r32,r32, r32,imm and "
                              "r32,[ebp+positive] stack-argument reads");
                }
                write_gpr(dst_index);
                known_zero[dst_index] = false;
            } else {
                return fail_at(kDiagCodeFormUnsupported, "v2_mov",
                               "V2 mov accepts only r32,r32, r32,imm and "
                               "r32,[ebp+positive] stack-argument reads");
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Movzx) {
            if (!memory_scope) {
                return fail_at(kDiagCodeFormUnsupported, "v2_movzx",
                               scope_name + " does not support movzx");
            }
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "v2_movzx",
                               scope_name +
                                   " movzx requires exactly two operands");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst_index = 0;
            if (!is_value_gpr32(dst, &dst_index)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_movzx",
                               scope_name +
                                   " movzx destination must be a 32-bit "
                                   "non-ESP/EBP GPR");
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_movzx",
                    "V2 memory movzx accepts only movzx r32, byte ptr "
                    "[base+disp] with a non-frame 32-bit base and no index");
            }
            // Byte general memory read: the base GPR is a register read,
            // never a stack argument.
            read_gpr(src.mem.base.index);
            write_gpr(dst_index);
            known_zero[dst_index] = false;
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Div) {
            if (memory_scope) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div",
                               "V2 memory does not support div; its closed "
                               "table has only guest memory reads");
            }
            if (insn.operand_count != 1 ||
                insn.operands[0].kind != OperandKind::Mem) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div",
                               "V2 div requires a 32-bit [ebp+positive] "
                               "stack-argument divisor");
            }
            // This slice's helper contract is EDX=0 (32-bit unsigned divide);
            // the high half must be provably zero at the div site.
            if (!known_zero[static_cast<u8>(Gpr32::Edx)]) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div_edx_zero",
                               "V2 div requires EDX to be provably zero "
                               "(xor edx,edx / mov edx,0) at the div site; "
                               "non-zero or unknown EDX is not supported");
            }
            if (!record_stack_read(insn.operands[0])) {
                return false;
            }
            read_gpr(static_cast<u8>(Gpr32::Eax));
            read_gpr(static_cast<u8>(Gpr32::Edx));
            write_gpr(static_cast<u8>(Gpr32::Eax));
            write_gpr(static_cast<u8>(Gpr32::Edx));
            known_zero[static_cast<u8>(Gpr32::Eax)] = false;
            known_zero[static_cast<u8>(Gpr32::Edx)] = false;
            // div flags are not materialized and never treated as a return
            // value; no flag consumer exists in this closed table.
            offset += insn.length;
            continue;
        }

        if (insn.op != Op::Add && insn.op != Op::Sub && insn.op != Op::And &&
            insn.op != Op::Or && insn.op != Op::Xor) {
            std::string form = "v2_op";
            if (!insn.mnemonic.empty()) {
                form += ":" + insn.mnemonic;
            }
            return fail_at(kDiagCodeFormUnsupported, std::move(form),
                           scope_name +
                               " rejects this instruction form");
        }
        if (insn.operand_count != 2) {
            return fail_at(kDiagCodeFormUnsupported, "v2_arithmetic",
                           scope_name +
                               " arithmetic requires exactly two operands");
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        u8 dst_index = 0;
        if (!is_value_gpr32(dst, &dst_index)) {
            return fail_at(kDiagCodeFormUnsupported, "v2_arithmetic",
                           scope_name +
                               " arithmetic destination must be a 32-bit "
                               "non-ESP/EBP GPR");
        }
        if (is_zeroing_idiom(insn, dst, src)) {
            write_gpr(dst_index);
            known_zero[dst_index] = true;
            offset += insn.length;
            continue;
        }
        read_gpr(dst_index);
        if (src.kind == OperandKind::Reg) {
            u8 src_index = 0;
            if (!is_value_gpr32(src, &src_index)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_arithmetic",
                               scope_name +
                                   " arithmetic source must be a 32-bit "
                                   "non-ESP/EBP GPR");
            }
            read_gpr(src_index);
        } else if (src.kind == OperandKind::Mem && memory_scope &&
                   v2_memory_read_operand(src, nullptr)) {
            // General 32-bit guest memory source: the base GPR is a register
            // read, never a stack argument.
            read_gpr(src.mem.base.index);
        } else if (src.kind != OperandKind::Imm) {
            return fail_at(
                kDiagCodeFormUnsupported, "v2_arithmetic",
                memory_scope
                    ? "V2 memory arithmetic accepts only r32,r32, r32,imm and "
                      "r32,[base+disp] guest memory reads"
                    : "V2 arithmetic accepts only r32,r32 and r32,imm");
        }
        write_gpr(dst_index);
        known_zero[dst_index] = false;
        offset += insn.length;
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            scope_name +
                                " facts analysis found no ret within the code "
                                "range",
                            function_ea, std::nullopt, std::nullopt));
    }

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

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

}  // namespace

bool analyze_v2_simple_frame_facts(std::span<const u8> code,
                                   guest_ea code_base, guest_ea function_ea,
                                   AbiFacts* out, Diagnostic* diagnostic) {
    return analyze_v2_impl(code, code_base, function_ea, false, out,
                           diagnostic);
}

bool analyze_v2_memory_facts(std::span<const u8> code, guest_ea code_base,
                             guest_ea function_ea, AbiFacts* out,
                             Diagnostic* diagnostic) {
    return analyze_v2_impl(code, code_base, function_ea, true, out,
                           diagnostic);
}

}  // namespace age::engine::codegen
