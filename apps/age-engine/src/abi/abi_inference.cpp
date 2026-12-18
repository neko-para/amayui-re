// Module 02 slice 02-1: minimal leaf ABI inference for the first vertical
// slice.
//
// See abi_inference.h for the closed precondition table, the inferred fields,
// the diagnostics, and the failure/output semantics.
#include "abi/abi_inference.h"

#include <string>
#include <utility>

namespace age::engine::abi {
namespace {

// Design 03 §5.1 / 02 §5 spelling; the only code this slice emits. Kept local
// so 02 does not depend on the 03 codegen headers just for a diagnostic string.
inline constexpr const char* kDiagCodeAbiMissing = "gen.abi_missing";

Diagnostic make_diagnostic(std::string form, std::string reason,
                           guest_ea fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = kDiagCodeAbiMissing;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.form = std::move(form);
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

}  // namespace

bool infer_leaf_abi_from_facts(const codegen::AbiFacts& facts, guest_ea function_ea,
                       GuestAbi* out, Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        "infer_leaf_abi_from_facts requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                "infer_leaf_abi_from_facts requires a non-zero function EA; 0 is the "
                "reserved null guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V1StraightLineLeaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V1StraightLineLeaf; 02-1 only consumes "
                "analyzed V1 straight-line leaf facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02-1 does not guess parameters or an ABI",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::NoStackAccess) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not NoStackAccess; 02-1 only "
                "infers ABIs for leaves with no stack access",
                function_ea));
    }
    if (!facts.stack_arg_reads.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has " +
                    std::to_string(facts.stack_arg_reads.size()) +
                    " entr(y/ies); 02-1 does not infer stack parameters or "
                    "arg-area layout",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02-1 does not infer address-taken/arg_area "
                    "parameters",
                function_ea));
    }
    if (facts.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is non-empty; 02-1 does not infer "
                "register parameters (ECX/EDX/etc.) and EBP is never a "
                "parameter",
                function_ea));
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02-1 requires exactly one normal return",
                function_ea));
    }
    const codegen::NormalReturn& normal_return = facts.normal_returns[0];
    if (normal_return.tail_jump) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_tail_jump",
                "AbiFacts.normal_returns[0].tail_jump is true; 02-1 does not "
                "infer tail-jump/forwarder ABIs",
                function_ea));
    }
    if (normal_return.ret_imm_bytes != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_ret_imm_bytes",
                "AbiFacts.normal_returns[0].ret_imm_bytes is " +
                    std::to_string(normal_return.ret_imm_bytes) +
                    "; 02-1 has no stack_arg_bytes facts to cross-check "
                    "callee-cleanup stack parameters (design 02 §2.4.3), so a "
                    "non-zero ret imm is rejected rather than guessed as a "
                    "Callee cleanup or a conflict",
                function_ea));
    }
    if (!facts.exit_writes.contains(Reg::EAX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain EAX; 02-1 only infers "
                "the slice's I32/EAX return and does not infer Void or other "
                "return kinds",
                function_ea));
    }

    // All preconditions hold. Build the result locally and assign it only at
    // the end so a failed call can never leave a half-built ABI behind.
    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc = Location{};
    result.this_unused = true;
    result.params_count = 0;
    result.params.clear();
    result.ret.kind = RetKind::I32;
    result.ret.value_cls = AbiClass::I32;
    result.ret.regs = RegSet::of(Reg::EAX);
    result.ret.width_bits = 32;
    // The ret_imm_bytes == 0 precondition above guarantees plain-ret Caller
    // cleanup; non-zero ret imm was rejected instead of guessing Callee
    // cleanup without stack_arg_bytes cross-check facts.
    result.cleanup.owner = CleanupOwner::Caller;
    result.cleanup.ret_imm_bytes = normal_return.ret_imm_bytes;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}


namespace {

bool infer_v2_impl(const codegen::AbiFacts& facts, guest_ea function_ea,
                   codegen::AbiFactsScope expected_scope,
                   const char* expected_scope_name,
                   const char* function_name, bool allow_single_stack_arg,
                   bool require_single_stack_arg,
                   const char* single_arg_scope_name, GuestAbi* out,
                   Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != expected_scope) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                std::string("AbiFacts.scope is not ") + expected_scope_name +
                    "; 02 V2 inference only consumes analyzed " +
                    expected_scope_name + " facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V2 does not guess stack parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::EbpFrame) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not EbpFrame; 02 V2 only infers "
                "the standard EBP-frame stack-parameter shape",
                function_ea));
    }
    if (facts.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is non-empty; 02 V2 does not infer "
                "register parameters (ECX this, EDX, etc.)",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02 V2 does not infer address-taken/arg_area "
                    "parameters",
                function_ea));
    }
    const std::size_t stack_arg_count = facts.stack_arg_reads.size();
    const bool count_ok =
        require_single_stack_arg
            ? stack_arg_count == 1
            : (allow_single_stack_arg ? (stack_arg_count == 1 ||
                                         stack_arg_count == 2)
                                      : stack_arg_count == 2);
    if (!count_ok) {
        const std::string single_scope =
            single_arg_scope_name != nullptr ? single_arg_scope_name
                                             : "V2 shift";
        const std::string count_reason =
            require_single_stack_arg
                ? "02 " + single_scope +
                      " inference requires exactly one 32-bit stack-argument "
                      "read"
                : (allow_single_stack_arg
                       ? "02 V2 memory inference requires one or two 32-bit "
                         "stack-argument reads"
                       : "02 V2 closed shape requires exactly two 32-bit "
                         "stack-argument reads");
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has " +
                    std::to_string(stack_arg_count) + " entr(y/ies); " +
                    count_reason,
                function_ea));
    }
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field ||
            read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads contains a read that is not a "
                    "plain 32-bit read-before-write EBP-relative stack "
                    "argument",
                    function_ea));
        }
    }
    // Accepted slot sets: two reads at [ebp+8] and [ebp+0Ch] in either
    // order (V2 simple-frame/flag/memory), or a single [ebp+8] read (V2 memory
    // or V2 shift only). A lone [ebp+0Ch] read is not a 1-parameter cdecl
    // shape and is rejected.
    bool slots_ok = false;
    if (stack_arg_count == 1) {
        slots_ok = (allow_single_stack_arg || require_single_stack_arg) &&
                   facts.stack_arg_reads[0].ebp_disp == 8;
    } else {
        const bool first_is_arg0 = facts.stack_arg_reads[0].ebp_disp == 8 &&
                                   facts.stack_arg_reads[1].ebp_disp == 12;
        const bool reversed = facts.stack_arg_reads[0].ebp_disp == 12 &&
                              facts.stack_arg_reads[1].ebp_disp == 8;
        slots_ok = first_is_arg0 || reversed;
    }
    if (!slots_ok) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_slots",
                require_single_stack_arg
                    ? std::string("AbiFacts.stack_arg_reads must be exactly "
                                  "[ebp+8]; the ") +
                          (single_arg_scope_name != nullptr
                               ? single_arg_scope_name
                               : "V2 shift") +
                          " closed shape does not infer other offsets"
                    : (allow_single_stack_arg
                           ? "AbiFacts.stack_arg_reads must be [ebp+8] alone "
                             "or exactly [ebp+8] and [ebp+0Ch]; the V2 memory "
                             "closed shape does not infer other offsets"
                           : "AbiFacts.stack_arg_reads must be exactly "
                             "[ebp+8] and [ebp+0Ch]; the V2 closed shape does "
                             "not infer other offsets"),
                function_ea));
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02 V2 requires exactly one normal return",
                function_ea));
    }
    const codegen::NormalReturn& normal_return = facts.normal_returns[0];
    if (normal_return.tail_jump) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_tail_jump",
                "AbiFacts.normal_returns[0].tail_jump is true; 02 V2 does not "
                "infer tail-jump/forwarder ABIs",
                function_ea));
    }
    if (normal_return.ret_imm_bytes != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_ret_imm_bytes",
                "AbiFacts.normal_returns[0].ret_imm_bytes is " +
                    std::to_string(normal_return.ret_imm_bytes) +
                    "; 02 V2 infers only plain-ret Caller cleanup (cdecl)",
                function_ea));
    }
    if (!facts.exit_writes.contains(Reg::EAX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain EAX; 02 V2 only infers "
                "the I32/EAX return",
                function_ea));
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc = Location{};
    result.this_unused = true;
    const u16 param_count = static_cast<u16>(stack_arg_count);
    result.params_count = param_count;
    result.params.clear();
    result.params.reserve(param_count);
    for (u16 i = 0; i < param_count; ++i) {
        GuestParam param;
        param.index = i;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    result.ret.kind = RetKind::I32;
    result.ret.value_cls = AbiClass::I32;
    result.ret.regs = RegSet::of(Reg::EAX);
    result.ret.width_bits = 32;
    result.cleanup.owner = CleanupOwner::Caller;
    result.cleanup.ret_imm_bytes = 0;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}

}  // namespace

bool infer_v2_simple_frame_abi_from_facts(const codegen::AbiFacts& facts,
                                          guest_ea function_ea, GuestAbi* out,
                                          Diagnostic* diagnostic) {
    return infer_v2_impl(facts, function_ea,
                         codegen::AbiFactsScope::V2SimpleFrameLeaf,
                         "V2SimpleFrameLeaf",
                         "infer_v2_simple_frame_abi_from_facts",
                         /*allow_single_stack_arg=*/false,
                         /*require_single_stack_arg=*/false, nullptr, out, diagnostic);
}

bool infer_v2_memory_abi_from_facts(const codegen::AbiFacts& facts,
                                    guest_ea function_ea, GuestAbi* out,
                                    Diagnostic* diagnostic) {
    return infer_v2_impl(facts, function_ea,
                         codegen::AbiFactsScope::V2MemoryLeaf, "V2MemoryLeaf",
                         "infer_v2_memory_abi_from_facts",
                         /*allow_single_stack_arg=*/true,
                         /*require_single_stack_arg=*/false, nullptr, out, diagnostic);
}

bool infer_v2_flag_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, GuestAbi* out,
                                  Diagnostic* diagnostic) {
    return infer_v2_impl(facts, function_ea,
                         codegen::AbiFactsScope::V2FlagLeaf, "V2FlagLeaf",
                         "infer_v2_flag_abi_from_facts",
                         /*allow_single_stack_arg=*/false,
                         /*require_single_stack_arg=*/false, nullptr, out, diagnostic);
}

bool infer_v2_shift_abi_from_facts(const codegen::AbiFacts& facts,
                                   guest_ea function_ea, GuestAbi* out,
                                   Diagnostic* diagnostic) {
    return infer_v2_impl(facts, function_ea,
                         codegen::AbiFactsScope::V2ShiftLeaf, "V2ShiftLeaf",
                         "infer_v2_shift_abi_from_facts",
                         /*allow_single_stack_arg=*/true,
                         /*require_single_stack_arg=*/true, "V2 shift", out, diagnostic);
}

bool infer_v2_write_abi_from_facts(const codegen::AbiFacts& facts,
                                   guest_ea function_ea, GuestAbi* out,
                                   Diagnostic* diagnostic) {
    return infer_v2_impl(facts, function_ea,
                         codegen::AbiFactsScope::V2WriteLeaf, "V2WriteLeaf",
                         "infer_v2_write_abi_from_facts",
                         /*allow_single_stack_arg=*/true,
                         /*require_single_stack_arg=*/true, "V2 write", out,
                         diagnostic);
}

bool infer_v2_write_read_abi_from_facts(const codegen::AbiFacts& facts,
                                        guest_ea function_ea, GuestAbi* out,
                                        Diagnostic* diagnostic) {
    const char* function_name = "infer_v2_write_read_abi_from_facts";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V2WriteReadLeaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V2WriteReadLeaf; 02 V2 write-read "
                "inference only consumes analyzed V2WriteReadLeaf facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V2 write-read does not guess stack "
                "parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::EbpFrame) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not EbpFrame; 02 V2 write-read "
                "only infers the standard EBP-frame stack-parameter shape",
                function_ea));
    }
    if (facts.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is non-empty; 02 V2 write-read does "
                "not infer register parameters (ECX this, EDX, etc.)",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02 V2 write-read does not infer "
                    "address-taken/arg_area parameters",
                function_ea));
    }
    if (!facts.saved_restored.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_saved_restored",
                "AbiFacts.saved_restored is non-empty; 02 V2 write-read does "
                "not infer callee-saved save/restore shapes",
                function_ea));
    }
    if (facts.stack_arg_reads.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has " +
                    std::to_string(facts.stack_arg_reads.size()) +
                    " entr(y/ies); 02 V2 write-read closed shape requires "
                    "exactly two 32-bit stack-argument reads",
                function_ea));
    }
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads contains a read that is not a "
                    "plain 32-bit read-before-write EBP-relative stack "
                    "argument",
                    function_ea));
        }
    }
    {
        const bool forward = facts.stack_arg_reads[0].ebp_disp == 8 &&
                             facts.stack_arg_reads[1].ebp_disp == 12;
        const bool reversed = facts.stack_arg_reads[0].ebp_disp == 12 &&
                              facts.stack_arg_reads[1].ebp_disp == 8;
        if (!forward && !reversed) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads must be exactly [ebp+8] and "
                    "[ebp+0Ch]; the V2 write-read closed shape does not infer "
                    "other offsets",
                    function_ea));
        }
    }
    if (facts.memory_reads.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_memory_reads",
                "AbiFacts.memory_reads has " +
                    std::to_string(facts.memory_reads.size()) +
                    " entr(y/ies); 02 V2 write-read closed shape requires "
                    "exactly one 32-bit general guest memory read",
                function_ea));
    }
    for (const codegen::MemoryRead& read : facts.memory_reads) {
        if (read.base == Reg::NONE || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_memory_reads",
                    "AbiFacts.memory_reads contains a read that is not a "
                    "32-bit general guest memory read with a non-frame base",
                    function_ea));
        }
    }
    if (facts.memory_writes.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_memory_writes",
                "AbiFacts.memory_writes has " +
                    std::to_string(facts.memory_writes.size()) +
                    " entr(y/ies); 02 V2 write-read closed shape requires "
                    "exactly one 32-bit general guest memory write",
                function_ea));
    }
    for (const codegen::MemoryWrite& write : facts.memory_writes) {
        if (write.base == Reg::NONE || write.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_memory_writes",
                    "AbiFacts.memory_writes contains a write that is not a "
                    "32-bit general guest memory write with a non-frame base",
                    function_ea));
        }
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02 V2 write-read requires exactly one normal "
                    "return",
                function_ea));
    }
    const codegen::NormalReturn& normal_return = facts.normal_returns[0];
    if (normal_return.tail_jump) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_tail_jump",
                "AbiFacts.normal_returns[0].tail_jump is true; 02 V2 "
                "write-read does not infer tail-jump/forwarder ABIs",
                function_ea));
    }
    if (normal_return.ret_imm_bytes != 8) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_ret_imm_bytes",
                "AbiFacts.normal_returns[0].ret_imm_bytes is " +
                    std::to_string(normal_return.ret_imm_bytes) +
                    "; 02 V2 write-read infers Callee cleanup with ret_imm_bytes "
                    "8 (two 32-bit I32 stack parameters occupy 8 bytes) and "
                    "rejects a mismatch rather than guessing",
                function_ea));
    }
    if (!facts.exit_writes.contains(Reg::EAX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain EAX; 02 V2 write-read "
                "only infers the I32/EAX return",
                function_ea));
    }
    const RegSet allowed_writes = RegSet::of(Reg::EAX)
                                      .with(Reg::ECX)
                                      .with(Reg::EDX);
    if ((facts.exit_writes.mask() & ~allowed_writes.mask()) != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes contains a register outside the "
                "EAX/ECX/EDX write set of the V2 write-read closed scope",
                function_ea));
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc = Location{};
    result.this_unused = true;
    result.params_count = 2;
    result.params.clear();
    result.params.reserve(2);
    for (u16 i = 0; i < 2; ++i) {
        GuestParam param;
        param.index = i;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    result.ret.kind = RetKind::I32;
    result.ret.value_cls = AbiClass::I32;
    result.ret.regs = RegSet::of(Reg::EAX);
    result.ret.width_bits = 32;
    result.cleanup.owner = CleanupOwner::Callee;
    result.cleanup.ret_imm_bytes = normal_return.ret_imm_bytes;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}


bool infer_v2_this_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, GuestAbi* out,
                                  Diagnostic* diagnostic) {
    const char* function_name = "infer_v2_this_abi_from_facts";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V2ThisLeaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V2ThisLeaf; 02 V2 thiscall inference "
                "only consumes analyzed V2ThisLeaf facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V2 thiscall does not guess stack "
                "parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::EbpFrame) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not EbpFrame; 02 V2 thiscall "
                "only infers the standard EBP-frame stack-parameter shape",
                function_ea));
    }
    if (facts.entry_live_in != RegSet::of(Reg::ECX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is not exactly {ECX}; 02 V2 thiscall "
                "infers ECX this and rejects missing this or extra register "
                "parameters",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02 V2 thiscall does not infer "
                    "address-taken/arg_area parameters",
                function_ea));
    }
    if (!facts.saved_restored.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_saved_restored",
                "AbiFacts.saved_restored is non-empty; 02 V2 thiscall does "
                "not infer callee-saved save/restore shapes",
                function_ea));
    }
    if (facts.stack_arg_reads.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has " +
                    std::to_string(facts.stack_arg_reads.size()) +
                    " entr(y/ies); 02 V2 thiscall closed shape requires "
                    "exactly two 32-bit stack-argument reads",
                function_ea));
    }
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads contains a read that is not a "
                    "plain 32-bit read-before-write EBP-relative stack "
                    "argument",
                    function_ea));
        }
    }
    {
        const bool forward = facts.stack_arg_reads[0].ebp_disp == 8 &&
                             facts.stack_arg_reads[1].ebp_disp == 12;
        const bool reversed = facts.stack_arg_reads[0].ebp_disp == 12 &&
                              facts.stack_arg_reads[1].ebp_disp == 8;
        if (!forward && !reversed) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads must be exactly [ebp+8] and "
                    "[ebp+0Ch]; the V2 thiscall closed shape does not infer "
                    "other offsets",
                    function_ea));
        }
    }
    if (!facts.memory_reads.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_memory_reads",
                "AbiFacts.memory_reads is non-empty; the V2 thiscall closed "
                "shape has no general guest memory reads",
                function_ea));
    }
    if (facts.memory_writes.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_memory_writes",
                "AbiFacts.memory_writes has " +
                    std::to_string(facts.memory_writes.size()) +
                    " entr(y/ies); the V2 thiscall closed shape requires "
                    "exactly two 32-bit ECX-based guest memory writes",
                function_ea));
    }
    for (const codegen::MemoryWrite& write : facts.memory_writes) {
        if (write.base != Reg::ECX || write.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_memory_writes",
                    "AbiFacts.memory_writes contains a write that is not a "
                    "32-bit guest write based on the ECX this pointer",
                    function_ea));
        }
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02 V2 thiscall requires exactly one normal "
                    "return",
                function_ea));
    }
    const codegen::NormalReturn& normal_return = facts.normal_returns[0];
    if (normal_return.tail_jump) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_tail_jump",
                "AbiFacts.normal_returns[0].tail_jump is true; 02 V2 thiscall "
                "does not infer tail-jump/forwarder ABIs",
                function_ea));
    }
    if (normal_return.ret_imm_bytes != 8) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_ret_imm_bytes",
                "AbiFacts.normal_returns[0].ret_imm_bytes is " +
                    std::to_string(normal_return.ret_imm_bytes) +
                    "; 02 V2 thiscall infers Callee cleanup with ret_imm_bytes "
                    "8 (two 32-bit I32 stack parameters occupy 8 bytes) and "
                    "rejects a mismatch rather than guessing",
                function_ea));
    }
    if (!facts.exit_writes.contains(Reg::EAX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain EAX; 02 V2 thiscall "
                "only infers the I32/EAX return",
                function_ea));
    }
    const RegSet allowed_writes = RegSet::of(Reg::EAX)
                                      .with(Reg::ECX)
                                      .with(Reg::EDX);
    if ((facts.exit_writes.mask() & ~allowed_writes.mask()) != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes contains a register outside the "
                "EAX/ECX/EDX write set of the V2 thiscall closed scope",
                function_ea));
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc.kind = Location::Kind::Reg;
    result.this_loc.reg = Reg::ECX;
    result.this_loc.reg_hi = Reg::NONE;
    result.this_loc.reg_width = 32;
    result.this_loc.stack_off = 0;
    result.this_loc.size = 4;
    result.this_unused = false;
    result.params_count = 3;
    result.params.clear();
    result.params.reserve(3);
    // Design 02 §2.4.3 step 3 / §4.1: the ECX this is first in host
    // parameter order and is written into GuestAbi.params (is_this=true,
    // location Register ECX), not only recorded in this_loc. The two guest
    // stack parameters follow at params[1]/params[2].
    GuestParam this_param;
    this_param.index = 0;
    this_param.cls = AbiClass::I32;
    this_param.size = 4;
    this_param.loc.kind = Location::Kind::Reg;
    this_param.loc.reg = Reg::ECX;
    this_param.loc.reg_hi = Reg::NONE;
    this_param.loc.reg_width = 32;
    this_param.loc.stack_off = 0;
    this_param.loc.size = 4;
    this_param.is_this = true;
    this_param.name_hint = nullptr;
    result.params.push_back(this_param);
    for (u16 i = 0; i < 2; ++i) {
        GuestParam param;
        param.index = static_cast<u16>(i + 1);
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    result.ret.kind = RetKind::I32;
    result.ret.value_cls = AbiClass::I32;
    result.ret.regs = RegSet::of(Reg::EAX);
    result.ret.width_bits = 32;
    result.cleanup.owner = CleanupOwner::Callee;
    result.cleanup.ret_imm_bytes = normal_return.ret_imm_bytes;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}

namespace {

bool infer_v3_impl(const codegen::AbiFacts& facts, guest_ea function_ea,
                   GuestAbi* out, Diagnostic* diagnostic) {
    const char* function_name = "infer_v3_cfg_abi_from_facts";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V3CfgLeaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V3CfgLeaf; 02 V3 inference only consumes "
                "analyzed V3 CFG facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V3 does not guess stack parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::EbpFrame) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not EbpFrame; 02 V3 only infers "
                "the standard EBP-frame stack-parameter shape",
                function_ea));
    }
    if (facts.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is non-empty; 02 V3 does not infer "
                "register parameters (ECX this, EDX, etc.)",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02 V3 does not infer address-taken/arg_area "
                    "parameters",
                function_ea));
    }
    if (facts.stack_arg_reads.size() != 3) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has " +
                    std::to_string(facts.stack_arg_reads.size()) +
                    " entr(y/ies); 02 V3 closed shape requires exactly three "
                    "32-bit stack-argument reads",
                function_ea));
    }
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads contains a read that is not a "
                    "plain 32-bit read-before-write EBP-relative stack "
                    "argument",
                    function_ea));
        }
    }
    bool slots_ok = true;
    bool seen[3] = {false, false, false};
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (read.ebp_disp == 8) {
            seen[0] = true;
        } else if (read.ebp_disp == 12) {
            seen[1] = true;
        } else if (read.ebp_disp == 16) {
            seen[2] = true;
        } else {
            slots_ok = false;
        }
    }
    slots_ok = slots_ok && seen[0] && seen[1] && seen[2];
    if (!slots_ok) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_slots",
                "AbiFacts.stack_arg_reads must be exactly [ebp+8], [ebp+0Ch] "
                "and [ebp+10h]; the V3 closed shape does not infer other "
                "offsets",
                function_ea));
    }
    if (facts.normal_returns.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02 V3 requires exactly two normal returns",
                function_ea));
    }
    for (const codegen::NormalReturn& normal_return : facts.normal_returns) {
        if (normal_return.tail_jump) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_tail_jump",
                    "AbiFacts.normal_returns contains a tail jump; 02 V3 does "
                    "not infer tail-jump/forwarder ABIs",
                    function_ea));
        }
        if (normal_return.ret_imm_bytes != 0) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_ret_imm_bytes",
                    "AbiFacts.normal_returns contains a non-zero ret imm; 02 "
                    "V3 infers only plain-ret Caller cleanup (cdecl)",
                    function_ea));
        }
    }
    if (!facts.exit_writes.contains(Reg::EAX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain EAX; 02 V3 only infers "
                "the I32/EAX return",
                function_ea));
    }

    // Consume the saved/restored facts: a saved+restored callee-saved
    // register must not be reported as a callee clobber, and each save must
    // have at least one restore site.
    Reg saved_regs[2] = {Reg::NONE, Reg::NONE};
    std::size_t saved_count = 0;
    for (const codegen::SavedRestored& saved : facts.saved_restored) {
        if (saved.reg != Reg::ESI && saved.reg != Reg::EDI) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored contains a register that is not "
                    "one of the V3 callee-saved registers ESI/EDI",
                    function_ea));
        }
        if (saved.restore_eas.empty()) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored entry has no restore site",
                    function_ea));
        }
        if (facts.exit_writes.contains(saved.reg)) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored lists a saved/restored register "
                    "in exit_writes; a saved/restored callee-saved register "
                    "is not a callee clobber",
                    function_ea));
        }
        for (std::size_t i = 0; i < saved_count; ++i) {
            if (saved_regs[i] == saved.reg) {
                return fail(
                    diagnostic,
                    make_diagnostic(
                        "facts_saved_restored",
                        "AbiFacts.saved_restored contains a duplicate register",
                        function_ea));
            }
        }
        if (saved_count >= 2) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored contains more than the two V3 "
                    "callee-saved registers",
                    function_ea));
        }
        saved_regs[saved_count++] = saved.reg;
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc = Location{};
    result.this_unused = true;
    result.params_count = 3;
    result.params.clear();
    result.params.reserve(3);
    for (u16 i = 0; i < 3; ++i) {
        GuestParam param;
        param.index = i;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    result.ret.kind = RetKind::I32;
    result.ret.value_cls = AbiClass::I32;
    result.ret.regs = RegSet::of(Reg::EAX);
    result.ret.width_bits = 32;
    result.cleanup.owner = CleanupOwner::Caller;
    result.cleanup.ret_imm_bytes = 0;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 2;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}

}  // namespace

bool infer_v3_cfg_abi_from_facts(const codegen::AbiFacts& facts,
                                 guest_ea function_ea, GuestAbi* out,
                                 Diagnostic* diagnostic) {
    return infer_v3_impl(facts, function_ea, out, diagnostic);
}


namespace {

bool infer_v2_i64_impl(const codegen::AbiFacts& facts, guest_ea function_ea,
                       GuestAbi* out, Diagnostic* diagnostic) {
    const char* function_name = "infer_v2_i64_abi_from_facts";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V2I64Leaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V2I64Leaf; 02 V2 I64 inference only "
                "consumes analyzed V2 I64 straight-line facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V2 I64 does not guess stack parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::EbpFrame) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not EbpFrame; 02 V2 I64 only "
                "infers the standard EBP-frame stack-parameter shape",
                function_ea));
    }
    if (facts.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is non-empty; 02 V2 I64 does not infer "
                "register parameters (ECX this, EDX, etc.)",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02 V2 I64 does not infer address-taken/"
                    "arg_area parameters",
                function_ea));
    }
    if (facts.stack_arg_reads.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has " +
                    std::to_string(facts.stack_arg_reads.size()) +
                    " entr(y/ies); 02 V2 I64 closed shape requires exactly one "
                    "32-bit stack-argument read",
                function_ea));
    }
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads contains a read that is not a "
                    "plain 32-bit read-before-write EBP-relative stack "
                    "argument",
                    function_ea));
        }
        if (read.ebp_disp != 8) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads must be exactly [ebp+8]; 02 V2 "
                    "I64 closed shape does not infer other offsets",
                    function_ea));
        }
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02 V2 I64 requires exactly one normal return",
                function_ea));
    }
    for (const codegen::NormalReturn& normal_return : facts.normal_returns) {
        if (normal_return.tail_jump) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_tail_jump",
                    "AbiFacts.normal_returns contains a tail jump; 02 V2 I64 "
                    "does not infer tail-jump/forwarder ABIs",
                    function_ea));
        }
        if (normal_return.ret_imm_bytes != 0) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_ret_imm_bytes",
                    "AbiFacts.normal_returns contains a non-zero ret imm; 02 "
                    "V2 I64 infers only plain-ret Caller cleanup (cdecl)",
                    function_ea));
        }
    }
    if (!facts.exit_writes.contains(Reg::EAX) ||
        !facts.exit_writes.contains(Reg::EDX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain both EAX and EDX; 02 "
                "V2 I64 only infers the EDX:EAX / I64 return",
                function_ea));
    }

    // Consume the saved/restored facts: a saved+restored callee-saved
    // register must not be reported as a callee clobber, and each save must
    // have at least one restore site.
    Reg saved_regs[2] = {Reg::NONE, Reg::NONE};
    std::size_t saved_count = 0;
    for (const codegen::SavedRestored& saved : facts.saved_restored) {
        if (saved.reg != Reg::ESI && saved.reg != Reg::EDI) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored contains a register that is not "
                    "one of the V2 I64 callee-saved registers ESI/EDI",
                    function_ea));
        }
        if (saved.restore_eas.empty()) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored entry has no restore site",
                    function_ea));
        }
        if (facts.exit_writes.contains(saved.reg)) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored lists a saved/restored register "
                    "in exit_writes; a saved/restored callee-saved register "
                    "is not a callee clobber",
                    function_ea));
        }
        for (std::size_t i = 0; i < saved_count; ++i) {
            if (saved_regs[i] == saved.reg) {
                return fail(
                    diagnostic,
                    make_diagnostic(
                        "facts_saved_restored",
                        "AbiFacts.saved_restored contains a duplicate register",
                        function_ea));
            }
        }
        if (saved_count >= 2) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_saved_restored",
                    "AbiFacts.saved_restored contains more than the two V2 "
                    "I64 callee-saved registers",
                    function_ea));
        }
        saved_regs[saved_count++] = saved.reg;
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc = Location{};
    result.this_unused = true;
    result.params_count = 1;
    result.params.clear();
    result.params.reserve(1);
    for (u16 i = 0; i < 1; ++i) {
        GuestParam param;
        param.index = i;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    result.ret.kind = RetKind::I64;
    result.ret.value_cls = AbiClass::I64;
    result.ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
    result.ret.width_bits = 64;
    result.cleanup.owner = CleanupOwner::Caller;
    result.cleanup.ret_imm_bytes = 0;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}

}  // namespace

bool infer_v2_i64_abi_from_facts(const codegen::AbiFacts& facts,
                                 guest_ea function_ea, GuestAbi* out,
                                 Diagnostic* diagnostic) {
    return infer_v2_i64_impl(facts, function_ea, out, diagnostic);
}


namespace {

bool infer_v2_fp_impl(const codegen::AbiFacts& facts, guest_ea function_ea,
                      GuestAbi* out, Diagnostic* diagnostic) {
    const char* function_name = "infer_v2_fp_abi_from_facts";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V2FpLeaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V2FpLeaf; 02 V2 FP inference only "
                "consumes analyzed V2 FP straight-line facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V2 FP does not guess stack parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::EbpFrame) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not EbpFrame; 02 V2 FP only "
                "infers the standard EBP-frame stack-parameter shape",
                function_ea));
    }
    if (facts.entry_live_in.mask() != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is non-empty; 02 V2 FP does not infer "
                "register parameters (ECX this, EDX, ST0, etc.)",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); 02 V2 FP does not infer address-taken/"
                    "arg_area parameters",
                function_ea));
    }
    if (!facts.saved_restored.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_saved_restored",
                "AbiFacts.saved_restored is non-empty; the V2 FP closed scope "
                "has no callee-saved save/restore and does not infer it",
                function_ea));
    }
    if (facts.flags_read != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_flags_read",
                "AbiFacts.flags_read is non-zero; the V2 FP closed scope has "
                "no flag consumer",
                function_ea));
    }
    bool saw_read_before_write = false;
    for (const codegen::StackArgRead& read : facts.stack_arg_reads) {
        if (!read.ebp_relative || read.byval_copy || read.object_field ||
            read.width_bits != 32 || read.ebp_disp != 8) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_stack_arg_slots",
                    "AbiFacts.stack_arg_reads contains a read that is not a "
                    "plain 32-bit EBP-relative [ebp+8] stack-argument read",
                    function_ea));
        }
        if (!read.written_before_read) {
            if (saw_read_before_write) {
                return fail(
                    diagnostic,
                    make_diagnostic(
                        "facts_stack_arg_slots",
                        "AbiFacts.stack_arg_reads contains more than one "
                        "read-before-write [ebp+8] parameter read; 02 V2 FP "
                        "infers exactly one I32 stack parameter",
                        function_ea));
            }
            saw_read_before_write = true;
        }
    }
    if (!saw_read_before_write) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads has no read-before-write [ebp+8] "
                "entry; the V2 FP scope requires one I32 stack parameter",
                function_ea));
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); 02 V2 FP requires exactly one normal return",
                function_ea));
    }
    for (const codegen::NormalReturn& normal_return : facts.normal_returns) {
        if (normal_return.tail_jump) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_tail_jump",
                    "AbiFacts.normal_returns contains a tail jump; 02 V2 FP "
                    "does not infer tail-jump/forwarder ABIs",
                    function_ea));
        }
        if (normal_return.ret_imm_bytes != 0) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "facts_ret_imm_bytes",
                    "AbiFacts.normal_returns contains a non-zero ret imm; 02 "
                    "V2 FP infers only plain-ret Caller cleanup (cdecl)",
                    function_ea));
        }
    }
    if (!facts.exit_writes.contains(Reg::ST0)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain ST0; 02 V2 FP only "
                "infers the F64/ST0 return",
                function_ea));
    }
    const RegSet allowed_writes =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX).with(Reg::ST0);
    if ((facts.exit_writes.mask() & ~allowed_writes.mask()) != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes contains a location outside the V2 FP "
                "closed scope's allowed writes EAX/ECX/EDX/ST0",
                function_ea));
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    result.this_loc = Location{};
    result.this_unused = true;
    result.params_count = 1;
    result.params.clear();
    result.params.reserve(1);
    GuestParam param;
    param.index = 0;
    param.cls = AbiClass::I32;
    param.size = 4;
    param.loc.kind = Location::Kind::Stack;
    param.loc.reg = Reg::NONE;
    param.loc.reg_hi = Reg::NONE;
    param.loc.reg_width = 32;
    param.loc.stack_off = 0;
    param.loc.size = 4;
    param.is_this = false;
    param.name_hint = nullptr;
    result.params.push_back(param);
    result.ret.kind = RetKind::F64;
    result.ret.value_cls = AbiClass::F64;
    result.ret.regs = RegSet::of(Reg::ST0);
    result.ret.width_bits = 64;
    result.cleanup.owner = CleanupOwner::Caller;
    result.cleanup.ret_imm_bytes = 0;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}

}  // namespace

bool infer_v2_fp_abi_from_facts(const codegen::AbiFacts& facts,
                                guest_ea function_ea, GuestAbi* out,
                                Diagnostic* diagnostic) {
    return infer_v2_fp_impl(facts, function_ea, out, diagnostic);
}

bool infer_v2_fastcall_abi_from_facts(const codegen::AbiFacts& facts,
                                      guest_ea function_ea, GuestAbi* out,
                                      Diagnostic* diagnostic) {
    const char* function_name = "infer_v2_fastcall_abi_from_facts";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != codegen::AbiFactsScope::V2FastcallLeaf) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_scope",
                "AbiFacts.scope is not V2FastcallLeaf; 02 V2 fastcall "
                "inference only consumes analyzed V2FastcallLeaf facts",
                function_ea));
    }
    if (facts.frame_unknown) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_frame_unknown",
                "AbiFacts.frame_unknown is true; the frame/parameter base is "
                "not analyzed, so 02 V2 fastcall does not guess parameters",
                function_ea));
    }
    if (facts.stack_base_model != codegen::StackBaseModel::NoStackAccess) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_base_model",
                "AbiFacts.stack_base_model is not NoStackAccess; the V2 "
                "fastcall closed scope is frameless with no stack access",
                function_ea));
    }
    if (facts.entry_live_in != RegSet::of(Reg::ECX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_entry_live_in",
                "AbiFacts.entry_live_in is not exactly {ECX}; V2 single-ECX "
                "probe inference treats ECX as the one Register ECX parameter "
                "and rejects missing or extra register parameters",
                function_ea));
    }
    if (!facts.arg_address_taken.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_arg_address_taken",
                "AbiFacts.arg_address_taken has " +
                    std::to_string(facts.arg_address_taken.size()) +
                    " entr(y/ies); V2 fastcall does not infer address-taken/"
                    "arg_area parameters",
                function_ea));
    }
    if (!facts.stack_arg_reads.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_stack_arg_reads",
                "AbiFacts.stack_arg_reads is non-empty; the V2 fastcall "
                "closed scope has no stack parameters",
                function_ea));
    }
    if (!facts.memory_reads.empty() || !facts.memory_writes.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_memory",
                "AbiFacts has guest memory reads/writes; the V2 fastcall "
                "closed scope has no guest memory",
                function_ea));
    }
    if (!facts.saved_restored.empty()) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_saved_restored",
                "AbiFacts.saved_restored is non-empty; V2 fastcall does not "
                "infer callee-saved save/restore shapes",
                function_ea));
    }
    if (facts.normal_returns.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_normal_returns",
                "AbiFacts.normal_returns has " +
                    std::to_string(facts.normal_returns.size()) +
                    " entr(y/ies); V2 fastcall requires exactly one normal "
                    "return",
                function_ea));
    }
    const codegen::NormalReturn& normal_return = facts.normal_returns[0];
    if (normal_return.tail_jump) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_tail_jump",
                "AbiFacts.normal_returns[0].tail_jump is true; V2 fastcall "
                "does not infer tail-jump/forwarder ABIs",
                function_ea));
    }
    if (normal_return.ret_imm_bytes != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_ret_imm_bytes",
                "AbiFacts.normal_returns[0].ret_imm_bytes is " +
                    std::to_string(normal_return.ret_imm_bytes) +
                    "; V2 fastcall infers Caller cleanup with ret_imm_bytes 0 "
                    "and rejects a nonzero ret imm rather than guessing",
                function_ea));
    }
    if (!facts.exit_writes.contains(Reg::EAX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes does not contain EAX; V2 fastcall only "
                "infers the I32/EAX return",
                function_ea));
    }
    const RegSet allowed_writes = RegSet::of(Reg::EAX)
                                      .with(Reg::ECX)
                                      .with(Reg::EDX);
    if ((facts.exit_writes.mask() & ~allowed_writes.mask()) != 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "facts_exit_writes",
                "AbiFacts.exit_writes contains a register outside the "
                "EAX/ECX/EDX write set of the V2 fastcall closed scope",
                function_ea));
    }

    // All preconditions hold. Build the result locally and assign it only at
    // the end so a failed call can never leave a half-built ABI behind.
    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;
    // Canonical probe-only single-ECX shape: this_loc is absent (informational
    // only, not in AbiKey). The target reads ECX at entry (entry_live_in ==
    // {ECX}), so the design's target property this_unused is false. This is
    // the unified single-ECX equivalence class shared by a single-argument
    // fastcall and a zero-stack-argument thiscall; it is not a call-site or
    // method-slot classification and does not implement general fastcall
    // inference (the corpus 0x4DCD50 two-register case is out of scope).
    result.this_loc = Location{};
    result.this_unused = false;
    result.params_count = 1;
    result.params.clear();
    result.params.reserve(1);
    GuestParam param;
    param.index = 0;
    param.cls = AbiClass::I32;
    param.size = 4;
    param.loc.kind = Location::Kind::Reg;
    param.loc.reg = Reg::ECX;
    param.loc.reg_hi = Reg::NONE;
    param.loc.reg_width = 32;
    param.loc.stack_off = 0;
    param.loc.size = 4;
    param.is_this = false;
    param.name_hint = nullptr;
    result.params.push_back(param);
    result.ret.kind = RetKind::I32;
    result.ret.value_cls = AbiClass::I32;
    result.ret.regs = RegSet::of(Reg::EAX);
    result.ret.width_bits = 32;
    result.cleanup.owner = CleanupOwner::Caller;
    result.cleanup.ret_imm_bytes = normal_return.ret_imm_bytes;
    result.cleanup.unique_ret = true;
    result.cleanup.normal_ret_count = 1;
    result.writes = facts.exit_writes;

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::abi
