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
inline constexpr const char* kCodeUndefValueUse = "gen.undef_value_use";

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

const char* gpr32_name(u8 index) {
    static constexpr const char* kNames[8] = {
        "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI",
    };
    return index < 8 ? kNames[index] : "?";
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
    if (index != nullptr) {
        *index = operand.reg.index;
    }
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

bool analyze_v2_flag_facts(std::span<const u8> code, guest_ea code_base,
                           guest_ea function_ea, AbiFacts* out,
                           Diagnostic* diagnostic) {
    const char* scope_name = "V2 flag";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            "V2 flag facts analysis requires a non-null output "
                            "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                "V2 flag facts require a non-zero function EA; 0 is the "
                "reserved null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                "V2 flag facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2FlagLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};
    FlagsMask flags_defined = 0;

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

        ClassifyResult classified = classify_v2_flag(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason),
                    function_ea, insn.ea,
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
                    kDiagCodeFormUnsupported, "v2_flag_stack_arg",
                    "V2 flag stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = false;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };
        auto record_memory_read = [&](const Operand& operand) -> bool {
            if (v2_simple_frame_arg_slot(operand, nullptr)) {
                return record_stack_read(operand);
            }
            if (v2_memory_read_operand(operand, nullptr)) {
                read_gpr(operand.mem.base.index);
                return true;
            }
            return fail_at(
                kDiagCodeFormUnsupported, "v2_flag_memory",
                "V2 flag has a memory operand outside the read-only 32-bit "
                "stack-slot or [base+disp] shapes");
        };

        // Accumulate the CF/ZF facts this scope tracks. The must-defined check
        // below makes a read of an undefined CF (sbb before any cmp/test/sbb/
        // neg) loud; there are no branches or other flag consumers here.
        result.flags_read |= facts.flags.read & (kFlagCf | kFlagZf);
        result.flags_written |= facts.flags.written & (kFlagCf | kFlagZf);

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_flag_frame_prologue",
                            "V2 flag requires push ebp as the first "
                            "instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_flag_frame_prologue",
                            "V2 flag requires mov ebp,esp immediately after "
                            "push ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_flag_frame_epilogue",
                            "V2 flag allows exactly one pop ebp, after the "
                            "body");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_flag_frame_epilogue",
                            "V2 flag requires pop ebp immediately before the "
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
                                "; the V2 flag facts range must end at ret");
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
                    break;
                }
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_flag_frame_structure",
                        "V2 flag rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_flag_frame_prologue",
                           "V2 flag requires push ebp; mov ebp,esp before the "
                           "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_flag_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 flag rejects instructions outside its facts "
                           "role");
        }

        // Must-defined CF/ZF reads: sbb reads CF (and no other instruction
        // reads flags in this scope). A read without a prior definition is
        // rejected rather than treated as an unknown input flag.
        const FlagsMask flag_read = facts.flags.read & (kFlagCf | kFlagZf);
        const FlagsMask flag_written = facts.flags.written & (kFlagCf | kFlagZf);
        if ((flag_read & ~flags_defined) != 0) {
            return fail_at(kCodeUndefValueUse, "v2_flag_undef_flag",
                           "V2 flag consumes CF/ZF before any defining "
                           "cmp/test/sbb/neg on the straight-line path");
        }
        flags_defined = (flags_defined & ~flag_written) | flag_written;

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_flag_mov",
                                   "V2 flag mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                read_gpr(src.reg.index);
            } else if (src.kind == OperandKind::Mem) {
                if (!record_memory_read(src)) {
                    return false;
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_mov",
                               "V2 flag rejects this mov source");
            }
            if (dst.kind != OperandKind::Reg || !is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_mov",
                               "V2 flag mov destination must be a 32-bit "
                               "non-frame GPR");
            }
            write_gpr(dst.reg.index);
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Cmp || insn.op == Op::Test) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                if (!record_memory_read(dst)) {
                    return false;
                }
            } else {
                if (!is_value_gpr32(dst, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_flag_cmp",
                                   "V2 flag cmp/test destination must be a "
                                   "non-frame GPR or read-only 32-bit memory");
                }
                read_gpr(dst.reg.index);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_flag_cmp",
                                   "V2 flag cmp/test source register must be "
                                   "a non-frame 32-bit GPR");
                }
                read_gpr(src.reg.index);
            } else if (src.kind == OperandKind::Mem) {
                if (!record_memory_read(src)) {
                    return false;
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_cmp",
                               "V2 flag rejects this cmp/test source");
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Sbb) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind != OperandKind::Reg || !is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_sbb",
                               "V2 flag sbb destination must be a 32-bit "
                               "non-frame GPR");
            }
            read_gpr(dst.reg.index);
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_flag_sbb",
                                   "V2 flag sbb source register must be a "
                                   "32-bit non-frame GPR");
                }
                read_gpr(src.reg.index);
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_sbb",
                               "V2 flag sbb accepts only r32,r32 and r32,imm");
            }
            write_gpr(dst.reg.index);
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Neg) {
            const Operand& dst = insn.operands[0];
            if (dst.kind != OperandKind::Reg || !is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_neg",
                               "V2 flag neg destination must be a 32-bit "
                               "non-frame GPR");
            }
            read_gpr(dst.reg.index);
            write_gpr(dst.reg.index);
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Lea) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind != OperandKind::Reg || !is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_lea",
                               "V2 flag lea destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind != OperandKind::Mem) {
                return fail_at(kDiagCodeFormUnsupported, "v2_flag_lea",
                               "V2 flag lea source must be a 32-bit arithmetic "
                               "memory-shaped operand");
            }
            // LEA arithmetic reads the base/index GPRs; it never reads guest
            // memory and never creates an address-taken fact.
            if (src.mem.has_base) {
                read_gpr(src.mem.base.index);
            }
            if (src.mem.has_index) {
                read_gpr(src.mem.index.index);
            }
            write_gpr(dst.reg.index);
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_flag_op",
                       "instruction form is outside the V2 flag closed table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 flag facts analysis found no ret within the "
                            "code range",
                            function_ea, std::nullopt, std::nullopt));
    }

    // Closed shape: exactly the two stack-argument slots [ebp+8]/[ebp+0Ch].
    if (result.stack_arg_reads.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_flag_stack_args",
                            "V2 flag requires exactly two 32-bit EBP stack-"
                            "argument reads ([ebp+8]/[ebp+0Ch]); got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea, std::nullopt, std::nullopt));
    }
    bool seen8 = false;
    bool seen12 = false;
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_flag_stack_args",
                                "V2 flag stack-argument read is not a plain "
                                "32-bit read-before-write EBP slot",
                                function_ea, std::nullopt, std::nullopt));
        }
        if (read.ebp_disp == 8) {
            seen8 = true;
        } else if (read.ebp_disp == 12) {
            seen12 = true;
        } else {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_flag_stack_args",
                                "V2 flag only accepts [ebp+8]/[ebp+0Ch] "
                                "stack-argument slots; got [ebp+" +
                                    std::to_string(read.ebp_disp) + "]",
                                function_ea, std::nullopt, std::nullopt));
        }
    }
    if (!seen8 || !seen12) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_flag_stack_args",
                            "V2 flag requires both [ebp+8] and [ebp+0Ch] "
                            "stack-argument reads",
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


// ---- Probe-only V2 I64 straight-line facts --------------------------------

bool analyze_v2_i64_facts(std::span<const u8> code, guest_ea code_base,
                          guest_ea function_ea, AbiFacts* out,
                          Diagnostic* diagnostic) {
    const char* scope_name = "V2 I64";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            "V2 I64 facts analysis requires a non-null output "
                            "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                "V2 I64 facts require a non-zero function EA; 0 is the "
                "reserved null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                "V2 I64 facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2I64Leaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};
    std::array<bool, 8> restored_frozen{};
    std::vector<u8> saved;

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

        ClassifyResult classified = classify_v2_i64(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason),
                    function_ea, insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.flags.read != 0) {
            return fail_at(kDiagCodeFormUnsupported, "v2_i64_flags",
                           "V2 I64 consumes flags; this straight-line scope "
                           "has no flag consumer");
        }
        result.flags_written |= facts.flags.written;

        auto read_gpr = [&](u8 index) -> bool {
            if (restored_frozen[index]) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_register",
                               "read of callee-saved register " +
                                   std::string(gpr32_name(index)) +
                                   " after its pop restore");
            }
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](u8 index) -> bool {
            if (restored_frozen[index]) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_register",
                               "write to callee-saved register " +
                                   std::string(gpr32_name(index)) +
                                   " after its pop restore");
            }
            written[index] = true;
            return true;
        };
        auto record_stack_read = [&](const Operand& operand) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_i64_stack_arg",
                    "V2 I64 stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = false;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_prologue",
                            "V2 I64 requires push ebp as the first instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_prologue",
                            "V2 I64 requires mov ebp,esp immediately after "
                            "push ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PushCalleeSaved: {
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_structure",
                            "V2 I64 callee-saved save appears outside the "
                            "standard EBP frame body");
                    }
                    const u8 index = insn.operands[0].reg.index;
                    if (restored_frozen[index]) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_structure",
                            "callee-saved register is saved again after its "
                            "restore");
                    }
                    if (written[index]) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_structure",
                            "callee-saved register is saved after it was "
                            "written; V2 I64 only supports saving the incoming "
                            "value");
                    }
                    for (u8 existing : saved) {
                        if (existing == index) {
                            return fail_at(
                                kDiagCodeFormUnsupported,
                                "v2_i64_frame_structure",
                                "callee-saved register is saved twice");
                        }
                    }
                    saved.push_back(index);
                    SavedRestored saved_entry;
                    saved_entry.reg =
                        abi_reg_for_gpr32(index).value_or(abi::Reg::NONE);
                    saved_entry.save_ea = insn.ea;
                    result.saved_restored.push_back(std::move(saved_entry));
                    break;
                }
                case StructuralKind::PopCalleeSaved: {
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_structure",
                            "V2 I64 callee-saved restore appears outside the "
                            "standard EBP frame body");
                    }
                    const u8 index = insn.operands[0].reg.index;
                    if (saved.empty() || saved.back() != index) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_structure",
                            "V2 I64 callee-saved restore does not match the "
                            "LIFO save order");
                    }
                    saved.pop_back();
                    restored_frozen[index] = true;
                    written[index] = true;
                    for (SavedRestored& record : result.saved_restored) {
                        if (record.reg == abi_reg_for_gpr32(index)) {
                            record.restore_eas.push_back(insn.ea);
                        }
                    }
                    break;
                }
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue || !saved.empty()) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_epilogue",
                            "V2 I64 allows exactly one pop ebp after the body "
                            "and after all callee-saved restores");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_i64_frame_epilogue",
                            "V2 I64 requires pop ebp immediately before the "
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
                                "; the V2 I64 facts range must end at ret");
                    }
                    if (written[static_cast<u8>(Gpr32::Eax)] == false ||
                        written[static_cast<u8>(Gpr32::Edx)] == false) {
                        return fail_at(
                            kCodeUndefValueUse, "ret_return_value",
                            "V2 I64 ret requires both EAX and EDX to be "
                            "defined (EDX:EAX / I64 return)");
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
                    break;
                }
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_i64_frame_structure",
                        "V2 I64 rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_i64_frame_prologue",
                           "V2 I64 requires push ebp; mov ebp,esp before the "
                           "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_i64_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 I64 rejects instructions outside its facts role");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_mov",
                               "V2 I64 mov destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_i64_mov",
                                   "V2 I64 mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    if (!record_stack_read(src)) {
                        return false;
                    }
                } else if (v2_memory_read_operand(src, nullptr)) {
                    if (!read_gpr(src.mem.base.index)) {
                        return false;
                    }
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_i64_mov",
                        "V2 I64 mov source memory is outside the read-only "
                        "32-bit [ebp+positive] / [base+disp] shapes");
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_mov",
                               "V2 I64 rejects this mov source");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Movzx) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_movzx",
                               "V2 I64 movzx destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_movzx",
                               "V2 I64 movzx source is not a byte "
                               "[base+disp] guest read");
            }
            if (!read_gpr(src.mem.base.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Cdq) {
            if (insn.operand_count != 0) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_cdq",
                               "V2 I64 cdq has no explicit operands");
            }
            if (!read_gpr(static_cast<u8>(Gpr32::Eax))) {
                return false;
            }
            if (!write_gpr(static_cast<u8>(Gpr32::Edx))) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Shl) {
            const Operand& dst = insn.operands[0];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_shl",
                               "V2 I64 shl destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (!read_gpr(dst.reg.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Shld) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_shld",
                               "V2 I64 shld destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (!is_value_gpr32(src, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_shld",
                               "V2 I64 shld source must be a 32-bit non-frame "
                               "GPR");
            }
            if (!read_gpr(dst.reg.index)) {
                return false;
            }
            if (!read_gpr(src.reg.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Or) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_or",
                               "V2 I64 or destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_i64_or",
                                   "V2 I64 or source register must be a "
                                   "32-bit non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_i64_or",
                               "V2 I64 or accepts only r32,r32 and r32,imm");
            }
            if (!read_gpr(dst.reg.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_i64_op",
                       "instruction form is outside the V2 I64 closed table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 I64 facts analysis found no ret within the "
                            "code range",
                            function_ea, std::nullopt, std::nullopt));
    }

    if (result.stack_arg_reads.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_i64_stack_args",
                            "V2 I64 requires exactly one 32-bit [ebp+8] "
                            "stack-argument read; got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea, std::nullopt, std::nullopt));
    }
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32 ||
            read.ebp_disp != 8) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_i64_stack_args",
                                "V2 I64 requires the plain 32-bit [ebp+8] "
                                "stack-argument read",
                                function_ea, std::nullopt, std::nullopt));
        }
    }

    std::array<bool, 8> callee_saved_saved{};
    for (const SavedRestored& saved_entry : result.saved_restored) {
        if (saved_entry.reg == abi::Reg::ESI) {
            callee_saved_saved[static_cast<u8>(Gpr32::Esi)] = true;
        } else if (saved_entry.reg == abi::Reg::EDI) {
            callee_saved_saved[static_cast<u8>(Gpr32::Edi)] = true;
        }
    }
    for (u8 index = 0; index < 8; ++index) {
        const std::optional<abi::Reg> reg = abi_reg_for_gpr32(index);
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[index]) {
            result.entry_live_in.add(*reg);
        }
        if (written[index] && !callee_saved_saved[index]) {
            result.exit_writes.add(*reg);
        }
    }

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

    *out = std::move(result);
    return true;
}

bool analyze_v2_shift_facts(std::span<const u8> code, guest_ea code_base,
                            guest_ea function_ea, AbiFacts* out,
                            Diagnostic* diagnostic) {
    const char* scope_name = "V2 shift";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            std::string(scope_name) +
                                " facts analysis requires a non-null output "
                                "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                std::string(scope_name) +
                    " facts require a non-zero function EA; 0 is the reserved "
                    "null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                std::string(scope_name) +
                    " facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2ShiftLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};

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

        ClassifyResult classified = classify_v2_shift(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason),
                    function_ea, insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.flags.read != 0) {
            return fail_at(kDiagCodeFormUnsupported, "v2_shift_flags",
                           "V2 shift consumes flags; this straight-line scope "
                           "has no flag consumer");
        }
        result.flags_written |= facts.flags.written;

        auto read_gpr = [&](u8 index) -> bool {
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](u8 index) -> bool {
            written[index] = true;
            return true;
        };
        auto record_stack_read = [&](const Operand& operand) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_shift_stack_arg",
                    "V2 shift stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = false;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_shift_frame_prologue",
                            "V2 shift requires push ebp as the first "
                            "instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_shift_frame_prologue",
                            "V2 shift requires mov ebp,esp immediately after "
                            "push ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_shift_frame_epilogue",
                            "V2 shift allows exactly one pop ebp after the body");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_shift_frame_epilogue",
                            "V2 shift requires pop ebp immediately before the "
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
                                "; the V2 shift facts range must end at ret");
                    }
                    if (!written[static_cast<u8>(Gpr32::Eax)]) {
                        return fail_at(
                            kCodeUndefValueUse, "ret_return_value",
                            "V2 shift ret requires EAX to be defined "
                            "(I32/EAX return)");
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
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_shift_frame_structure",
                        "V2 shift rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_shift_frame_prologue",
                           "V2 shift requires push ebp; mov ebp,esp before the "
                           "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_shift_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 shift rejects instructions outside its facts "
                           "role");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_mov",
                               "V2 shift mov destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_shift_mov",
                                   "V2 shift mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    if (!record_stack_read(src)) {
                        return false;
                    }
                } else if (v2_memory_read_operand(src, nullptr)) {
                    if (!read_gpr(src.mem.base.index)) {
                        return false;
                    }
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_shift_mov",
                        "V2 shift mov source memory is outside the read-only "
                        "32-bit [ebp+positive] / [base+disp] shapes");
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_mov",
                               "V2 shift rejects this mov source");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Movzx) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_movzx",
                               "V2 shift movzx destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_movzx",
                               "V2 shift movzx source is not a byte "
                               "[base+disp] guest read");
            }
            if (!read_gpr(src.mem.base.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Shl) {
            const Operand& dst = insn.operands[0];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_shl",
                               "V2 shift shl destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (!read_gpr(dst.reg.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Or) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_or",
                               "V2 shift or destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_shift_or",
                                   "V2 shift or source register must be a "
                                   "32-bit non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_shift_or",
                               "V2 shift or accepts only r32,r32 and r32,imm");
            }
            if (!read_gpr(dst.reg.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_shift_op",
                       "instruction form is outside the V2 shift closed table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 shift facts analysis found no ret within the "
                            "code range",
                            function_ea, std::nullopt, std::nullopt));
    }

    if (result.stack_arg_reads.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_shift_stack_args",
                            "V2 shift requires exactly one 32-bit [ebp+8] "
                            "stack-argument read; got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea, std::nullopt, std::nullopt));
    }
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32 ||
            read.ebp_disp != 8) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_shift_stack_args",
                                "V2 shift requires the plain 32-bit [ebp+8] "
                                "stack-argument read",
                                function_ea, std::nullopt, std::nullopt));
        }
    }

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

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

    *out = std::move(result);
    return true;
}


bool analyze_v2_fp_facts(std::span<const u8> code, guest_ea code_base,
                         guest_ea function_ea, AbiFacts* out,
                         Diagnostic* diagnostic) {
    const char* scope_name = "V2 FP";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            std::string(scope_name) +
                                " facts analysis requires a non-null output "
                                "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                std::string(scope_name) +
                    " facts require a non-zero function EA; 0 is the reserved "
                    "null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                std::string(scope_name) +
                    " facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2FpLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};

    bool saw_push_ebp = false;
    bool saw_frame_base = false;
    bool in_epilogue = false;
    bool saw_ret = false;
    bool st0_defined = false;
    bool slot_written = false;
    std::size_t fld_count = 0;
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

        ClassifyResult classified = classify_v2_fp(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason),
                    function_ea, insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.flags.read != 0) {
            return fail_at(kDiagCodeFormUnsupported, "v2_fp_flags",
                           "V2 FP consumes flags; this straight-line scope has "
                           "no flag consumer");
        }
        result.flags_written |= facts.flags.written;

        auto read_gpr = [&](u8 index) -> bool {
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](u8 index) -> bool {
            written[index] = true;
            return true;
        };
        auto record_stack_read = [&](const Operand& operand,
                                     bool written_before_read) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_fp_stack_arg",
                    "V2 FP stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits &&
                    existing.written_before_read == written_before_read) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = written_before_read;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_fp_frame_prologue",
                            "V2 FP requires push ebp as the first instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_fp_frame_prologue",
                            "V2 FP requires mov ebp,esp immediately after push "
                            "ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_fp_frame_epilogue",
                            "V2 FP allows exactly one pop ebp after the body");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_fp_frame_epilogue",
                            "V2 FP requires pop ebp immediately before the "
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
                                "; the V2 FP facts range must end at ret");
                    }
                    if (!st0_defined || fld_count != 1) {
                        return fail_at(
                            kCodeUndefValueUse, "ret_return_value",
                            "V2 FP ret requires ST0 to be defined by the one "
                            "fld dword (F64/ST0 return)");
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
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_fp_frame_structure",
                        "V2 FP rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_fp_frame_prologue",
                           "V2 FP requires push ebp; mov ebp,esp before the "
                           "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_fp_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 FP rejects instructions outside its facts role");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_simple_frame_arg_slot(dst, &disp) ||
                    !is_value_gpr32(src, nullptr)) {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_fp_mov",
                        "V2 FP arg-slot write must be mov [ebp+positive],r32");
                }
                if (disp != 8) {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_fp_mov",
                        "V2 FP only accepts the arg-slot write [ebp+8]; other "
                        "stack slots are not modeled guest memory");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
                slot_written = true;
                offset += insn.length;
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_fp_mov",
                               "V2 FP mov destination must be a 32-bit "
                               "non-frame EAX/ECX/EDX GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_fp_mov",
                                   "V2 FP mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_simple_frame_arg_slot(src, &disp)) {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_fp_mov",
                        "V2 FP mov source memory must be the [ebp+positive] "
                        "stack-argument slot; general guest memory is rejected");
                }
                if (!record_stack_read(src, slot_written)) {
                    return false;
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_fp_mov",
                               "V2 FP rejects this mov source");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::And || insn.op == Op::Or) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_fp_logic",
                               "V2 FP and/or destination must be a 32-bit "
                               "non-frame EAX/ECX/EDX GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_fp_logic",
                                   "V2 FP and/or source register must be a "
                                   "32-bit non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_fp_logic",
                               "V2 FP and/or accepts only r32,r32 and r32,imm");
            }
            if (!read_gpr(dst.reg.index)) {
                return false;
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Fld) {
            const Operand& src = insn.operands[0];
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(src, &disp) ||
                src.width_bits != 32) {
                return fail_at(kDiagCodeFormUnsupported, "v2_fp_fld",
                               "V2 FP only accepts fld dword ptr [ebp+positive]");
            }
            if (fld_count != 0) {
                return fail_at(kDiagCodeFormUnsupported, "v2_fp_fld",
                               "V2 FP accepts exactly one fld dword; x87 stack "
                               "depth/topology is not modeled");
            }
            if (!record_stack_read(src, slot_written)) {
                return false;
            }
            ++fld_count;
            st0_defined = true;
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_fp_op",
                       "instruction form is outside the V2 FP closed table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 FP facts analysis found no ret within the code "
                            "range",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (fld_count != 1) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_fp_fld",
                            "V2 FP requires exactly one fld dword [ebp+arg]; "
                            "got " + std::to_string(fld_count),
                            function_ea, std::nullopt, std::nullopt));
    }
    bool saw_read_before_write = false;
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.byval_copy || read.object_field ||
            read.width_bits != 32 || read.ebp_disp != 8) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_fp_stack_args",
                                "V2 FP requires plain 32-bit [ebp+8] stack-"
                                "argument reads",
                                function_ea, std::nullopt, std::nullopt));
        }
        if (!read.written_before_read) {
            if (saw_read_before_write) {
                return fail(
                    diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "v2_fp_stack_args",
                                    "V2 FP requires exactly one read-before-write "
                                    "[ebp+8] parameter read",
                                    function_ea, std::nullopt, std::nullopt));
            }
            saw_read_before_write = true;
        }
    }
    if (!saw_read_before_write) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_fp_stack_args",
                            "V2 FP requires one read-before-write [ebp+8] "
                            "stack-argument read; the arg-slot write alone is "
                            "not parameter evidence",
                            function_ea, std::nullopt, std::nullopt));
    }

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
    result.exit_writes.add(abi::Reg::ST0);

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

    *out = std::move(result);
    return true;
}

bool analyze_v2_write_facts(std::span<const u8> code, guest_ea code_base,
                            guest_ea function_ea, AbiFacts* out,
                            Diagnostic* diagnostic) {
    const char* scope_name = "V2 write";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            std::string(scope_name) +
                                " facts analysis requires a non-null output "
                                "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                std::string(scope_name) +
                    " facts require a non-zero function EA; 0 is the reserved "
                    "null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                std::string(scope_name) +
                    " facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2WriteLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};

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

        ClassifyResult classified = classify_v2_write(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason),
                    function_ea, insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.flags.read != 0) {
            return fail_at(kDiagCodeFormUnsupported, "v2_write_flags",
                           "V2 write consumes flags; this straight-line scope "
                           "has no flag consumer");
        }
        result.flags_written |= facts.flags.written;

        auto read_gpr = [&](u8 index) -> bool {
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](u8 index) -> bool {
            written[index] = true;
            return true;
        };
        auto record_stack_read = [&](const Operand& operand) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_write_stack_arg",
                    "V2 write stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = false;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_write_frame_prologue",
                            "V2 write requires push ebp as the first "
                            "instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_write_frame_prologue",
                            "V2 write requires mov ebp,esp immediately after "
                            "push ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_write_frame_epilogue",
                            "V2 write allows exactly one pop ebp after the "
                            "body");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_write_frame_epilogue",
                            "V2 write requires pop ebp immediately before the "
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
                                "; the V2 write facts range must end at ret");
                    }
                    if (!written[static_cast<u8>(Gpr32::Eax)]) {
                        return fail_at(
                            kCodeUndefValueUse, "ret_return_value",
                            "V2 write ret requires EAX to be defined "
                            "(I32/EAX return)");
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
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_write_frame_structure",
                        "V2 write rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_write_frame_prologue",
                           "V2 write requires push ebp; mov ebp,esp before the "
                           "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_write_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 write rejects instructions outside its facts "
                           "role");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Xor) {
            const Operand& dst = insn.operands[0];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_write_xor",
                               "V2 write xor destination must be a 32-bit "
                               "non-frame EAX/ECX/EDX GPR");
            }
            // Zeroing idiom: the two operands are the same register; the
            // instruction reads neither operand and writes the destination.
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand(dst, &disp)) {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_write_mov",
                        "V2 write guest store must be mov [base+disp],r32 "
                        "with a non-frame 32-bit base and no index");
                }
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_write_mov",
                                   "V2 write store source must be a 32-bit "
                                   "non-frame GPR");
                }
                const std::optional<abi::Reg> base_reg =
                    abi_reg_for_gpr32(dst.mem.base.index);
                if (!base_reg.has_value()) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_write_mov",
                                   "V2 write base register is not a recordable "
                                   "non-frame GPR");
                }
                if (!read_gpr(dst.mem.base.index)) {
                    return false;
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
                MemoryWrite write;
                write.ea = insn.ea;
                write.base = *base_reg;
                write.disp = disp;
                write.width_bits = dst.width_bits;
                result.memory_writes.push_back(write);
                offset += insn.length;
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_write_mov",
                               "V2 write mov destination must be a 32-bit "
                               "non-frame EAX/ECX/EDX GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported, "v2_write_mov",
                                   "V2 write mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    if (!record_stack_read(src)) {
                        return false;
                    }
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_write_mov",
                        "V2 write mov source memory must be the read-only "
                        "[ebp+positive] stack-argument slot; general guest "
                        "memory reads are rejected");
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_write_mov",
                               "V2 write rejects this mov source");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_write_op",
                       "instruction form is outside the V2 write closed table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 write facts analysis found no ret within the "
                            "code range",
                            function_ea, std::nullopt, std::nullopt));
    }

    if (result.stack_arg_reads.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "v2_write_stack_args",
                            "V2 write requires exactly one 32-bit [ebp+8] "
                            "stack-argument read; got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea, std::nullopt, std::nullopt));
    }
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32 ||
            read.ebp_disp != 8) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_write_stack_args",
                                "V2 write requires the plain 32-bit [ebp+8] "
                                "stack-argument read",
                                function_ea, std::nullopt, std::nullopt));
        }
    }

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

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

    *out = std::move(result);
    return true;
}

bool analyze_v2_write_read_facts(std::span<const u8> code, guest_ea code_base,
                                 guest_ea function_ea, AbiFacts* out,
                                 Diagnostic* diagnostic) {
    const char* scope_name = "V2 write-read";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            std::string(scope_name) +
                                " facts analysis requires a non-null output "
                                "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                std::string(scope_name) +
                    " facts require a non-zero function EA; 0 is the reserved "
                    "null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                std::string(scope_name) +
                    " facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2WriteReadLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};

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
            classify_v2_write_read(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason), function_ea,
                    insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.flags.read != 0) {
            return fail_at(kDiagCodeFormUnsupported, "v2_write_read_flags",
                           "V2 write-read consumes flags; this straight-line "
                           "scope has no flag consumer");
        }
        result.flags_written |= facts.flags.written;

        auto read_gpr = [&](u8 index) -> bool {
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](u8 index) -> bool {
            written[index] = true;
            return true;
        };
        auto record_stack_read = [&](const Operand& operand) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_write_read_stack_arg",
                    "V2 write-read stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = false;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_write_read_frame_prologue",
                            "V2 write-read requires push ebp as the first "
                            "instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_write_read_frame_prologue",
                            "V2 write-read requires mov ebp,esp immediately "
                            "after push ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_write_read_frame_epilogue",
                            "V2 write-read allows exactly one pop ebp after the "
                            "body");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_write_read_frame_epilogue",
                            "V2 write-read requires pop ebp immediately before "
                            "the return");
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
                                "; the V2 write-read facts range must end at "
                                "ret");
                    }
                    const u16 ret_imm =
                        facts.structure == StructuralKind::RetImm
                            ? static_cast<u16>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != 8u) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_write_read_ret_imm",
                            "V2 write-read requires ret imm16 with "
                            "ret_imm_bytes == 8 (stdcall cleanup metadata for "
                            "the two 32-bit stack arguments); got " +
                                std::to_string(ret_imm));
                    }
                    if (!written[static_cast<u8>(Gpr32::Eax)]) {
                        return fail_at(
                            kCodeUndefValueUse, "ret_return_value",
                            "V2 write-read ret requires EAX to be defined "
                            "(I32/EAX return)");
                    }
                    NormalReturn normal_return;
                    normal_return.ea = insn.ea;
                    normal_return.ret_imm_bytes = ret_imm;
                    normal_return.tail_jump = false;
                    result.normal_returns.push_back(normal_return);
                    saw_ret = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported,
                        "v2_write_read_frame_structure",
                        "V2 write-read rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_write_read_frame_prologue",
                           "V2 write-read requires push ebp; mov ebp,esp "
                           "before the body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_write_read_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 write-read rejects instructions outside its "
                           "facts role");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Xor) {
            const Operand& dst = insn.operands[0];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_write_read_xor",
                               "V2 write-read xor destination must be a 32-bit "
                               "non-frame EAX/ECX/EDX GPR");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand(dst, &disp)) {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_write_read_mov",
                        "V2 write-read guest store must be mov [base+disp],r32 "
                        "with a non-frame 32-bit base and no index");
                }
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported,
                                   "v2_write_read_mov",
                                   "V2 write-read store source must be a 32-bit "
                                   "non-frame GPR");
                }
                const std::optional<abi::Reg> base_reg =
                    abi_reg_for_gpr32(dst.mem.base.index);
                if (!base_reg.has_value()) {
                    return fail_at(kDiagCodeFormUnsupported,
                                   "v2_write_read_mov",
                                   "V2 write-read base register is not a "
                                   "recordable non-frame GPR");
                }
                if (!read_gpr(dst.mem.base.index)) {
                    return false;
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
                MemoryWrite write;
                write.ea = insn.ea;
                write.base = *base_reg;
                write.disp = disp;
                write.width_bits = dst.width_bits;
                result.memory_writes.push_back(write);
                offset += insn.length;
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_write_read_mov",
                               "V2 write-read mov destination must be a 32-bit "
                               "non-frame EAX/ECX/EDX GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported,
                                   "v2_write_read_mov",
                                   "V2 write-read mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    if (!record_stack_read(src)) {
                        return false;
                    }
                } else if (v2_memory_read_operand(src, &disp)) {
                    const std::optional<abi::Reg> base_reg =
                        abi_reg_for_gpr32(src.mem.base.index);
                    if (!base_reg.has_value()) {
                        return fail_at(kDiagCodeFormUnsupported,
                                       "v2_write_read_mov",
                                       "V2 write-read read base register is "
                                       "not a recordable non-frame GPR");
                    }
                    if (!read_gpr(src.mem.base.index)) {
                        return false;
                    }
                    MemoryRead read;
                    read.ea = insn.ea;
                    read.base = *base_reg;
                    read.disp = disp;
                    read.width_bits = src.width_bits;
                    result.memory_reads.push_back(read);
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_write_read_mov",
                        "V2 write-read mov source memory must be the read-only "
                        "[ebp+positive] stack-argument slot or a 32-bit "
                        "[base+disp] guest memory read with a non-frame base "
                        "and no index");
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_write_read_mov",
                               "V2 write-read rejects this mov source");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_write_read_op",
                       "instruction form is outside the V2 write-read closed "
                       "table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 write-read facts analysis found no ret within "
                            "the code range",
                            function_ea, std::nullopt, std::nullopt));
    }

    if (result.stack_arg_reads.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported,
                            "v2_write_read_stack_args",
                            "V2 write-read requires exactly two 32-bit "
                            "[ebp+8]/[ebp+0Ch] stack-argument reads; got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea, std::nullopt, std::nullopt));
    }
    bool saw_arg0 = false;
    bool saw_arg1 = false;
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported,
                                "v2_write_read_stack_args",
                                "V2 write-read requires plain 32-bit "
                                "read-before-write [ebp+8]/[ebp+0Ch] stack "
                                "arguments",
                                function_ea, std::nullopt, std::nullopt));
        }
        if (read.ebp_disp == 8) {
            saw_arg0 = true;
        } else if (read.ebp_disp == 12) {
            saw_arg1 = true;
        } else {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported,
                                "v2_write_read_stack_args",
                                "V2 write-read stack-argument reads must be "
                                "exactly [ebp+8] and [ebp+0Ch]",
                                function_ea, std::nullopt, std::nullopt));
        }
    }
    if (!saw_arg0 || !saw_arg1) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported,
                            "v2_write_read_stack_args",
                            "V2 write-read requires both [ebp+8] and "
                            "[ebp+0Ch] stack-argument reads",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (result.memory_reads.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeFormUnsupported, "v2_write_read_memory_reads",
                "V2 write-read requires exactly one 32-bit general guest "
                "memory read; got " +
                    std::to_string(result.memory_reads.size()),
                function_ea, std::nullopt, std::nullopt));
    }
    for (const MemoryRead& read : result.memory_reads) {
        if (read.base == abi::Reg::NONE || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "v2_write_read_memory_reads",
                    "V2 write-read memory-read fact must be a 32-bit "
                    "general guest read with a non-frame base",
                    function_ea, std::nullopt, std::nullopt));
        }
    }
    if (result.memory_writes.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeFormUnsupported, "v2_write_read_memory_writes",
                "V2 write-read requires exactly one 32-bit general guest "
                "memory write; got " +
                    std::to_string(result.memory_writes.size()),
                function_ea, std::nullopt, std::nullopt));
    }
    for (const MemoryWrite& write : result.memory_writes) {
        if (write.base == abi::Reg::NONE || write.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "v2_write_read_memory_writes",
                    "V2 write-read memory-write fact must be a 32-bit "
                    "general guest write with a non-frame base",
                    function_ea, std::nullopt, std::nullopt));
        }
    }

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

    if (result.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeFormUnsupported, "v2_write_read_entry_live_in",
                "V2 write-read has a GPR read before any write; the closed "
                "scope has no register parameters (entry_live_in must be "
                "empty, including EBX/ESI/EDI reads)",
                function_ea, std::nullopt, std::nullopt));
    }

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

    *out = std::move(result);
    return true;
}

bool analyze_v2_this_facts(std::span<const u8> code, guest_ea code_base,
                           guest_ea function_ea, AbiFacts* out,
                           Diagnostic* diagnostic) {
    const char* scope_name = "V2 thiscall";
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_result",
                            std::string(scope_name) +
                                " facts analysis requires a non-null output "
                                "pointer",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "function_ea",
                std::string(scope_name) +
                    " facts require a non-zero function EA; 0 is the reserved "
                    "null guest_fn32",
                function_ea, std::nullopt, std::nullopt));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic(
                kFactsCodeLayoutMismatch, "code_base",
                std::string(scope_name) +
                    " facts require code_base == function_ea; code_base=" +
                    format_ea(code_base) +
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
    result.scope = AbiFactsScope::V2ThisLeaf;

    std::array<bool, 8> live_in{};
    std::array<bool, 8> written{};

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
            classify_v2_this(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(
                diagnostic,
                make_diagnostic(
                    code_name, std::move(form), std::move(reason), function_ea,
                    insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.flags.read != 0) {
            return fail_at(kDiagCodeFormUnsupported, "v2_this_flags",
                           "V2 thiscall consumes flags; this straight-line "
                           "scope has no flag consumer");
        }
        result.flags_written |= facts.flags.written;

        auto read_gpr = [&](u8 index) -> bool {
            if (!written[index]) {
                live_in[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](u8 index) -> bool {
            written[index] = true;
            return true;
        };
        auto record_stack_read = [&](const Operand& operand) -> bool {
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_this_stack_arg",
                    "V2 thiscall stack-argument read is not a 32-bit "
                    "[ebp+positive] slot");
            }
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == operand.width_bits) {
                    return true;
                }
            }
            StackArgRead read;
            read.address = 0;
            read.width_bits = operand.width_bits;
            read.written_before_read = false;
            read.byval_copy = false;
            read.object_field = false;
            read.ebp_relative = true;
            read.ebp_disp = disp;
            result.stack_arg_reads.push_back(read);
            return true;
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_this_frame_prologue",
                            "V2 thiscall requires push ebp as the first "
                            "instruction");
                    }
                    saw_push_ebp = true;
                    break;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_this_frame_prologue",
                            "V2 thiscall requires mov ebp,esp immediately "
                            "after push ebp");
                    }
                    saw_frame_base = true;
                    break;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_this_frame_epilogue",
                            "V2 thiscall allows exactly one pop ebp after the "
                            "body");
                    }
                    in_epilogue = true;
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_this_frame_epilogue",
                            "V2 thiscall requires pop ebp immediately before "
                            "the return");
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
                                "; the V2 thiscall facts range must end at "
                                "ret");
                    }
                    const u16 ret_imm =
                        facts.structure == StructuralKind::RetImm
                            ? static_cast<u16>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != 8u) {
                        return fail_at(
                            kDiagCodeFormUnsupported,
                            "v2_this_ret_imm",
                            "V2 thiscall requires ret imm16 with "
                            "ret_imm_bytes == 8 (thiscall Callee cleanup "
                            "metadata for the two 32-bit stack arguments); got " +
                                std::to_string(ret_imm));
                    }
                    if (!written[static_cast<u8>(Gpr32::Eax)]) {
                        return fail_at(
                            kCodeUndefValueUse, "ret_return_value",
                            "V2 thiscall ret requires EAX to be defined "
                            "(I32/EAX return)");
                    }
                    NormalReturn normal_return;
                    normal_return.ea = insn.ea;
                    normal_return.ret_imm_bytes = ret_imm;
                    normal_return.tail_jump = false;
                    result.normal_returns.push_back(normal_return);
                    saw_ret = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported,
                        "v2_this_frame_structure",
                        "V2 thiscall rejects this structural form");
            }
            offset += insn.length;
            continue;
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_this_frame_prologue",
                           "V2 thiscall requires push ebp; mov ebp,esp "
                           "before the body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported,
                           "v2_this_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "facts_role",
                           "V2 thiscall rejects instructions outside its "
                           "facts role");
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand(dst, &disp)) {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_this_mov",
                        "V2 thiscall guest store must be mov [base+disp],r32 "
                        "with a non-frame 32-bit base and no index");
                }
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported,
                                   "v2_this_mov",
                                   "V2 thiscall store source must be a 32-bit "
                                   "non-frame GPR");
                }
                const std::optional<abi::Reg> base_reg =
                    abi_reg_for_gpr32(dst.mem.base.index);
                if (!base_reg.has_value()) {
                    return fail_at(kDiagCodeFormUnsupported,
                                   "v2_this_mov",
                                   "V2 thiscall base register is not a "
                                   "recordable non-frame GPR");
                }
                if (!read_gpr(dst.mem.base.index)) {
                    return false;
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
                MemoryWrite write;
                write.ea = insn.ea;
                write.base = *base_reg;
                write.disp = disp;
                write.width_bits = dst.width_bits;
                result.memory_writes.push_back(write);
                offset += insn.length;
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_this_mov",
                               "V2 thiscall mov destination must be a 32-bit "
                               "non-frame GPR");
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_value_gpr32(src, nullptr)) {
                    return fail_at(kDiagCodeFormUnsupported,
                                   "v2_this_mov",
                                   "V2 thiscall mov source must be a 32-bit "
                                   "non-frame GPR");
                }
                if (!read_gpr(src.reg.index)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    if (!record_stack_read(src)) {
                        return false;
                    }
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_this_mov",
                        "V2 thiscall mov source memory must be the read-only "
                        "[ebp+positive] stack-argument slot; general guest "
                        "memory reads are rejected");
                }
            } else if (src.kind != OperandKind::Imm) {
                return fail_at(kDiagCodeFormUnsupported, "v2_this_mov",
                               "V2 thiscall rejects this mov source");
            }
            if (!write_gpr(dst.reg.index)) {
                return false;
            }
            offset += insn.length;
            continue;
        }

        return fail_at(kDiagCodeFormUnsupported, "v2_this_op",
                       "instruction form is outside the V2 thiscall closed "
                       "table");
    }

    if (!saw_ret) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported, "facts_epilogue",
                            "V2 thiscall facts analysis found no ret within the "
                            "code range",
                            function_ea, std::nullopt, std::nullopt));
    }

    if (result.stack_arg_reads.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported,
                            "v2_this_stack_args",
                            "V2 thiscall requires exactly two 32-bit "
                            "[ebp+8]/[ebp+0Ch] stack-argument reads; got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea, std::nullopt, std::nullopt));
    }
    bool saw_arg0 = false;
    bool saw_arg1 = false;
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported,
                                "v2_this_stack_args",
                                "V2 thiscall requires plain 32-bit "
                                "read-before-write [ebp+8]/[ebp+0Ch] stack "
                                "arguments",
                                function_ea, std::nullopt, std::nullopt));
        }
        if (read.ebp_disp == 8) {
            saw_arg0 = true;
        } else if (read.ebp_disp == 12) {
            saw_arg1 = true;
        } else {
            return fail(
                diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported,
                                "v2_this_stack_args",
                                "V2 thiscall stack-argument reads must be "
                                "exactly [ebp+8] and [ebp+0Ch]",
                                function_ea, std::nullopt, std::nullopt));
        }
    }
    if (!saw_arg0 || !saw_arg1) {
        return fail(
            diagnostic,
            make_diagnostic(kDiagCodeFormUnsupported,
                            "v2_this_stack_args",
                            "V2 thiscall requires both [ebp+8] and "
                            "[ebp+0Ch] stack-argument reads",
                            function_ea, std::nullopt, std::nullopt));
    }
    if (result.memory_writes.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeFormUnsupported, "v2_this_memory_writes",
                "V2 thiscall requires exactly two 32-bit general guest "
                "memory writes; got " +
                    std::to_string(result.memory_writes.size()),
                function_ea, std::nullopt, std::nullopt));
    }
    for (const MemoryWrite& write : result.memory_writes) {
        if (write.base != abi::Reg::ECX || write.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "v2_this_memory_writes",
                    "V2 thiscall memory-write fact must be a 32-bit general "
                    "guest write based on the ECX this pointer",
                    function_ea, std::nullopt, std::nullopt));
        }
    }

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

    if (result.entry_live_in != abi::RegSet::of(abi::Reg::ECX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeFormUnsupported, "v2_this_entry_live_in",
                "V2 thiscall requires ECX as the only GPR read before write "
                "(the incoming this pointer); any other entry live-in "
                "(including EBX/ESI/EDI and additional register parameters) is "
                "rejected",
                function_ea, std::nullopt, std::nullopt));
    }

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen
