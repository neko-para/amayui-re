// Module 02 slice 02-1: minimal leaf ABI inference for the first vertical
// slice, plus the P3 generic ABI inference.
//
// See abi_inference.h for the closed precondition table of each legacy entry
// point, the inferred fields, the diagnostics, and the failure/output
// semantics. All 12 legacy infer_* entry points below are behavior-preserving
// wrappers over infer_guest_abi: the per-shape check order and diagnostic
// prose live in static data policies; the derivation itself is one generic
// function and contains no ABI-name/scope/capability branch.
#include "abi/abi_inference.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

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

bool fail_error(AbiInferenceError* error, const char* form,
                std::string reason) {
    if (error != nullptr) {
        error->form = form;
        error->reason = std::move(reason);
    }
    return false;
}

void replace_all(std::string& text, const char* needle,
                 const std::string& value) {
    const std::string from(needle);
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), value);
        pos += value.size();
    }
}

// `reason` templates may contain {count} and {ret_imm}; all other text is
// copied verbatim (the legacy prose).
std::string format_reason(std::string text, std::size_t count = 0,
                          unsigned ret_imm = 0) {
    replace_all(text, "{count}", std::to_string(count));
    replace_all(text, "{ret_imm}", std::to_string(ret_imm));
    return text;
}

const std::string& message_or(const AbiInferenceCheck& check, std::size_t index) {
    if (index < check.messages.size()) {
        return check.messages[index];
    }
    return check.reason;
}

// --- generic check constructors (data only; no ABI-name branch) -----------

AbiInferenceCheck ck_frame_known(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::FrameKnown;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_stack_base(codegen::StackBaseModel model,
                                std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::StackBaseModel;
    check.stack_base_model = model;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_entry_empty(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::EntryLiveInEmpty;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_entry_equals(RegSet regs, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::EntryLiveInEquals;
    check.regs = regs;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_arg_address_taken_empty(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::ArgAddressTakenEmpty;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_stack_count(u16 min_count, u16 max_count,
                                 std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::StackArgReadsCount;
    check.min_count = min_count;
    check.max_count = max_count;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_stack_plain(std::string reason,
                                 bool allow_written_before_read = false,
                                 bool require_disp = false, u16 disp = 0,
                                 bool reject_duplicate_read_before_write = false,
                                 std::string duplicate_reason = {}) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::StackArgPlainReads;
    check.reason = std::move(reason);
    check.allow_written_before_read = allow_written_before_read;
    check.require_disp = require_disp;
    check.disp = disp;
    check.reject_duplicate_read_before_write =
        reject_duplicate_read_before_write;
    if (!duplicate_reason.empty()) {
        check.messages.push_back(std::move(duplicate_reason));
    }
    return check;
}

AbiInferenceCheck ck_stack_slots(std::vector<std::vector<u16>> slot_sets,
                                 std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::StackArgSlotSets;
    check.slot_sets = std::move(slot_sets);
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_stack_rbr_at_least(u16 min_count, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::StackArgReadBeforeWriteAtLeast;
    check.min_count = min_count;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_normal_count(u16 min_count, u16 max_count,
                                  std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::NormalReturnCount;
    check.min_count = min_count;
    check.max_count = max_count;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_normal_no_tail(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::NormalReturnNoTailJump;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_normal_ret_imm(u16 ret_imm_bytes, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::NormalReturnRetImm;
    check.ret_imm_bytes = ret_imm_bytes;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_normal_shape(u16 ret_imm_bytes,
                                  std::string tail_reason,
                                  std::string ret_imm_reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::NormalReturnShape;
    check.ret_imm_bytes = ret_imm_bytes;
    check.reason = std::move(tail_reason);
    check.messages.push_back(std::move(ret_imm_reason));
    return check;
}

AbiInferenceCheck ck_exit_contains(RegSet regs, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::ExitWritesContains;
    check.regs = regs;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_exit_allowed(RegSet regs, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::ExitWritesAllowedMask;
    check.regs = regs;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_saved_empty(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::SavedRestoredEmpty;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_saved_valid(std::vector<std::string> messages) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::SavedRestoredValid;
    check.messages = std::move(messages);
    return check;
}

AbiInferenceCheck ck_memory_reads_count(u16 min_count, u16 max_count,
                                        std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::MemoryReadsCount;
    check.min_count = min_count;
    check.max_count = max_count;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_memory_reads_valid(u8 width_bits, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::MemoryReadsValid;
    check.width_bits = width_bits;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_memory_writes_count(u16 min_count, u16 max_count,
                                         std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::MemoryWritesCount;
    check.min_count = min_count;
    check.max_count = max_count;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_memory_writes_valid(Reg required_base,
                                         bool require_non_none_base,
                                         u8 width_bits, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::MemoryWritesValid;
    check.required_base = required_base;
    check.require_non_none_base = require_non_none_base;
    check.width_bits = width_bits;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_memory_empty(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::MemoryReadsWritesEmpty;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_flags_read_zero(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::FlagsReadZero;
    check.reason = std::move(reason);
    return check;
}

// Evaluate one policy constraint over the evidence. The constraint kind is
// the only branch; no ABI name/scope/capability is consulted.
bool eval_check(const AbiInferenceCheck& check, const AbiEvidence& evidence,
                AbiInferenceError* error) {
    using Kind = AbiInferenceCheck::Kind;
    switch (check.kind) {
        case Kind::FrameKnown:
            if (!evidence.frame_known) {
                return fail_error(error, "facts_frame_unknown",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::StackBaseModel:
            if (evidence.stack_base_model != check.stack_base_model) {
                return fail_error(error, "facts_stack_base_model",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::EntryLiveInEmpty:
            if (evidence.entry_live_in.mask() != 0) {
                return fail_error(error, "facts_entry_live_in",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::EntryLiveInEquals:
            if (!(evidence.entry_live_in == check.regs)) {
                return fail_error(error, "facts_entry_live_in",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::ArgAddressTakenEmpty:
            if (!evidence.arg_address_taken.empty()) {
                return fail_error(
                    error, "facts_arg_address_taken",
                    format_reason(check.reason,
                                  evidence.arg_address_taken.size()));
            }
            return true;
        case Kind::StackArgReadsCount:
            if (evidence.stack_arg_reads.size() < check.min_count ||
                evidence.stack_arg_reads.size() > check.max_count) {
                return fail_error(
                    error, "facts_stack_arg_reads",
                    format_reason(check.reason,
                                  evidence.stack_arg_reads.size()));
            }
            return true;
        case Kind::StackArgPlainReads: {
            bool saw_read_before_write = false;
            for (const codegen::StackArgRead& read :
                 evidence.stack_arg_reads) {
                const bool plain =
                    read.ebp_relative && !read.byval_copy &&
                    !read.object_field && read.width_bits == 32 &&
                    (check.allow_written_before_read ||
                     !read.written_before_read) &&
                    (!check.require_disp || read.ebp_disp == check.disp);
                if (!plain) {
                    return fail_error(error, "facts_stack_arg_slots",
                                      format_reason(check.reason));
                }
                if (check.reject_duplicate_read_before_write &&
                    !read.written_before_read) {
                    if (saw_read_before_write) {
                        return fail_error(
                            error, "facts_stack_arg_slots",
                            format_reason(message_or(check, 0)));
                    }
                    saw_read_before_write = true;
                }
            }
            return true;
        }
        case Kind::StackArgSlotSets: {
            std::vector<u16> disps;
            disps.reserve(evidence.stack_arg_reads.size());
            for (const codegen::StackArgRead& read :
                 evidence.stack_arg_reads) {
                disps.push_back(static_cast<u16>(read.ebp_disp));
            }
            std::sort(disps.begin(), disps.end());
            bool matched = false;
            for (const std::vector<u16>& accepted : check.slot_sets) {
                if (disps == accepted) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                return fail_error(error, "facts_stack_arg_slots",
                                  format_reason(check.reason));
            }
            return true;
        }
        case Kind::StackArgReadBeforeWriteAtLeast: {
            std::size_t read_before_write = 0;
            for (const codegen::StackArgRead& read :
                 evidence.stack_arg_reads) {
                if (!read.written_before_read) {
                    ++read_before_write;
                }
            }
            if (read_before_write < check.min_count) {
                return fail_error(
                    error, "facts_stack_arg_reads",
                    format_reason(check.reason, read_before_write));
            }
            return true;
        }
        case Kind::NormalReturnCount:
            if (evidence.normal_returns.size() < check.min_count ||
                evidence.normal_returns.size() > check.max_count) {
                return fail_error(
                    error, "facts_normal_returns",
                    format_reason(check.reason,
                                  evidence.normal_returns.size()));
            }
            return true;
        case Kind::NormalReturnNoTailJump:
            for (const codegen::NormalReturn& normal_return :
                 evidence.normal_returns) {
                if (normal_return.tail_jump) {
                    return fail_error(error, "facts_tail_jump",
                                      format_reason(check.reason));
                }
            }
            return true;
        case Kind::NormalReturnRetImm:
            for (const codegen::NormalReturn& normal_return :
                 evidence.normal_returns) {
                if (normal_return.ret_imm_bytes != check.ret_imm_bytes) {
                    return fail_error(
                        error, "facts_ret_imm_bytes",
                        format_reason(check.reason, 0,
                                      normal_return.ret_imm_bytes));
                }
            }
            return true;
        case Kind::NormalReturnShape:
            for (const codegen::NormalReturn& normal_return :
                 evidence.normal_returns) {
                if (normal_return.tail_jump) {
                    return fail_error(error, "facts_tail_jump",
                                      format_reason(check.reason));
                }
                if (normal_return.ret_imm_bytes != check.ret_imm_bytes) {
                    return fail_error(
                        error, "facts_ret_imm_bytes",
                        format_reason(message_or(check, 0), 0,
                                      normal_return.ret_imm_bytes));
                }
            }
            return true;
        case Kind::ExitWritesContains:
            for (u8 raw = 0; raw < static_cast<u8>(Reg::NONE); ++raw) {
                const Reg reg = static_cast<Reg>(raw);
                if (check.regs.contains(reg) &&
                    !evidence.exit_writes.contains(reg)) {
                    return fail_error(error, "facts_exit_writes",
                                      format_reason(check.reason));
                }
            }
            return true;
        case Kind::ExitWritesAllowedMask:
            if ((evidence.exit_writes.mask() & ~check.regs.mask()) != 0) {
                return fail_error(error, "facts_exit_writes",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::SavedRestoredEmpty:
            if (!evidence.saved_restored.empty()) {
                return fail_error(error, "facts_saved_restored",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::SavedRestoredValid: {
            std::vector<Reg> saved_regs;
            saved_regs.reserve(evidence.saved_restored.size());
            for (const codegen::SavedRestored& saved :
                 evidence.saved_restored) {
                if (saved.reg == Reg::NONE ||
                    !check.saved_allowed.contains(saved.reg)) {
                    return fail_error(
                        error, "facts_saved_restored",
                        format_reason(message_or(check, 0)));
                }
                if (saved.restore_eas.empty()) {
                    return fail_error(
                        error, "facts_saved_restored",
                        format_reason(message_or(check, 1)));
                }
                if (evidence.exit_writes.contains(saved.reg)) {
                    return fail_error(
                        error, "facts_saved_restored",
                        format_reason(message_or(check, 2)));
                }
                for (Reg existing : saved_regs) {
                    if (existing == saved.reg) {
                        return fail_error(
                            error, "facts_saved_restored",
                            format_reason(message_or(check, 3)));
                    }
                }
                if (saved_regs.size() >= check.max_saved_count) {
                    return fail_error(
                        error, "facts_saved_restored",
                        format_reason(message_or(check, 4)));
                }
                saved_regs.push_back(saved.reg);
            }
            return true;
        }
        case Kind::MemoryReadsCount:
            if (evidence.memory_reads.size() < check.min_count ||
                evidence.memory_reads.size() > check.max_count) {
                return fail_error(
                    error, "facts_memory_reads",
                    format_reason(check.reason, evidence.memory_reads.size()));
            }
            return true;
        case Kind::MemoryReadsValid:
            for (const codegen::MemoryRead& read : evidence.memory_reads) {
                if (read.base == Reg::NONE ||
                    read.width_bits != check.width_bits) {
                    return fail_error(error, "facts_memory_reads",
                                      format_reason(check.reason));
                }
            }
            return true;
        case Kind::MemoryWritesCount:
            if (evidence.memory_writes.size() < check.min_count ||
                evidence.memory_writes.size() > check.max_count) {
                return fail_error(
                    error, "facts_memory_writes",
                    format_reason(check.reason,
                                  evidence.memory_writes.size()));
            }
            return true;
        case Kind::MemoryWritesValid:
            for (const codegen::MemoryWrite& write : evidence.memory_writes) {
                const bool bad =
                    write.width_bits != check.width_bits ||
                    (check.require_non_none_base && write.base == Reg::NONE) ||
                    (check.required_base != Reg::NONE &&
                     write.base != check.required_base);
                if (bad) {
                    return fail_error(error, "facts_memory_writes",
                                      format_reason(check.reason));
                }
            }
            return true;
        case Kind::MemoryReadsWritesEmpty:
            if (!evidence.memory_reads.empty() ||
                !evidence.memory_writes.empty()) {
                return fail_error(error, "facts_memory",
                                  format_reason(check.reason));
            }
            return true;
        case Kind::FlagsReadZero:
            if (evidence.flags_read != 0) {
                return fail_error(error, "facts_flags_read",
                                  format_reason(check.reason));
            }
            return true;
    }
    return true;
}

ReturnDesc i32_eax_return() {
    ReturnDesc ret;
    ret.kind = RetKind::I32;
    ret.value_cls = AbiClass::I32;
    ret.regs = RegSet::of(Reg::EAX);
    ret.width_bits = 32;
    return ret;
}

ReturnDesc i64_edx_eax_return() {
    ReturnDesc ret;
    ret.kind = RetKind::I64;
    ret.value_cls = AbiClass::I64;
    ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
    ret.width_bits = 64;
    return ret;
}

ReturnDesc f64_st0_return() {
    ReturnDesc ret;
    ret.kind = RetKind::F64;
    ret.value_cls = AbiClass::F64;
    ret.regs = RegSet::of(Reg::ST0);
    ret.width_bits = 64;
    return ret;
}

// A legacy entry point: identity/scope defense (kept in the wrapper, not in
// policy) plus one static data policy.
struct LegacyShape {
    const char* function_name = "";
    codegen::AbiFactsScope scope = codegen::AbiFactsScope::Unanalyzed;
    const char* scope_reason = "";
    AbiInferencePolicy policy;
};

constexpr const char* kPlainStackArgReadReason =
    "AbiFacts.stack_arg_reads contains a read that is not a plain 32-bit read-before-write EBP-relative stack argument";
constexpr const char* kSavedNoRestoreReason =
    "AbiFacts.saved_restored entry has no restore site";
constexpr const char* kSavedInExitWritesReason =
    "AbiFacts.saved_restored lists a saved/restored register in exit_writes; a saved/restored callee-saved register is not a callee clobber";
constexpr const char* kSavedDuplicateReason =
    "AbiFacts.saved_restored contains a duplicate register";

// --- static per-shape policy data -----------------------------------------

LegacyShape make_v2_stack_shape(
    const char* function_name, codegen::AbiFactsScope scope,
    const char* scope_reason, const char* stack_count_reason,
    std::vector<std::vector<u16>> slot_sets, const char* slot_reason,
    u16 min_stack_args, u16 max_stack_args) {
    LegacyShape shape;
    shape.function_name = function_name;
    shape.scope = scope;
    shape.scope_reason = scope_reason;
    shape.policy.ret = i32_eax_return();
    shape.policy.ecx_role = EcxRole::NotAParameter;
    shape.policy.checks = {
        ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V2 does not guess stack parameters"),
        ck_stack_base(codegen::StackBaseModel::EbpFrame, "AbiFacts.stack_base_model is not EbpFrame; 02 V2 only infers the standard EBP-frame stack-parameter shape"),
        ck_entry_empty("AbiFacts.entry_live_in is non-empty; 02 V2 does not infer register parameters (ECX this, EDX, etc.)"),
        ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02 V2 does not infer address-taken/arg_area parameters"),
        ck_stack_count(min_stack_args, max_stack_args, stack_count_reason),
        ck_stack_plain(kPlainStackArgReadReason),
        ck_stack_slots(std::move(slot_sets), slot_reason),
        ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); 02 V2 requires exactly one normal return"),
        ck_normal_no_tail("AbiFacts.normal_returns[0].tail_jump is true; 02 V2 does not infer tail-jump/forwarder ABIs"),
        ck_normal_ret_imm(0, "AbiFacts.normal_returns[0].ret_imm_bytes is {ret_imm}; 02 V2 infers only plain-ret Caller cleanup (cdecl)"),
        ck_exit_contains(RegSet::of(Reg::EAX), "AbiFacts.exit_writes does not contain EAX; 02 V2 only infers the I32/EAX return"),
    };
    return shape;
}

const LegacyShape& shape_v1() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_leaf_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V1StraightLineLeaf;
        s.scope_reason = "AbiFacts.scope is not V1StraightLineLeaf; 02-1 only consumes analyzed V1 straight-line leaf facts";
        s.policy.ret = i32_eax_return();
        s.policy.ecx_role = EcxRole::NotAParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02-1 does not guess parameters or an ABI"),
            ck_stack_base(codegen::StackBaseModel::NoStackAccess, "AbiFacts.stack_base_model is not NoStackAccess; 02-1 only infers ABIs for leaves with no stack access"),
            ck_stack_count(0, 0, "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02-1 does not infer stack parameters or arg-area layout"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02-1 does not infer address-taken/arg_area parameters"),
            ck_entry_empty("AbiFacts.entry_live_in is non-empty; 02-1 does not infer register parameters (ECX/EDX/etc.) and EBP is never a parameter"),
            ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); 02-1 requires exactly one normal return"),
            ck_normal_no_tail("AbiFacts.normal_returns[0].tail_jump is true; 02-1 does not infer tail-jump/forwarder ABIs"),
            ck_normal_ret_imm(0, "AbiFacts.normal_returns[0].ret_imm_bytes is {ret_imm}; 02-1 has no stack_arg_bytes facts to cross-check callee-cleanup stack parameters (design 02 §2.4.3), so a non-zero ret imm is rejected rather than guessed as a Callee cleanup or a conflict"),
            ck_exit_contains(RegSet::of(Reg::EAX), "AbiFacts.exit_writes does not contain EAX; 02-1 only infers the slice's I32/EAX return and does not infer Void or other return kinds"),
        };
        return s;
    }();
    return shape;
}

const LegacyShape& shape_v2_simple() {
    static const LegacyShape shape = [] {
        return make_v2_stack_shape(
            "infer_v2_simple_frame_abi_from_facts",
            codegen::AbiFactsScope::V2SimpleFrameLeaf,
            "AbiFacts.scope is not V2SimpleFrameLeaf; 02 V2 inference only consumes analyzed V2SimpleFrameLeaf facts",
            "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 closed shape requires exactly two 32-bit stack-argument reads",
            std::vector<std::vector<u16>>{{8, 12}},
            "AbiFacts.stack_arg_reads must be exactly [ebp+8] and [ebp+0Ch]; the V2 closed shape does not infer other offsets",
            2, 2);
    }();
    return shape;
}

const LegacyShape& shape_v2_memory() {
    static const LegacyShape shape = [] {
        return make_v2_stack_shape(
            "infer_v2_memory_abi_from_facts",
            codegen::AbiFactsScope::V2MemoryLeaf,
            "AbiFacts.scope is not V2MemoryLeaf; 02 V2 inference only consumes analyzed V2MemoryLeaf facts",
            "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 memory inference requires one or two 32-bit stack-argument reads",
            std::vector<std::vector<u16>>{{8}, {8, 12}},
            "AbiFacts.stack_arg_reads must be [ebp+8] alone or exactly [ebp+8] and [ebp+0Ch]; the V2 memory closed shape does not infer other offsets",
            1, 2);
    }();
    return shape;
}

const LegacyShape& shape_v2_flag() {
    static const LegacyShape shape = [] {
        return make_v2_stack_shape(
            "infer_v2_flag_abi_from_facts",
            codegen::AbiFactsScope::V2FlagLeaf,
            "AbiFacts.scope is not V2FlagLeaf; 02 V2 inference only consumes analyzed V2FlagLeaf facts",
            "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 closed shape requires exactly two 32-bit stack-argument reads",
            std::vector<std::vector<u16>>{{8, 12}},
            "AbiFacts.stack_arg_reads must be exactly [ebp+8] and [ebp+0Ch]; the V2 closed shape does not infer other offsets",
            2, 2);
    }();
    return shape;
}

const LegacyShape& shape_v2_shift() {
    static const LegacyShape shape = [] {
        return make_v2_stack_shape(
            "infer_v2_shift_abi_from_facts",
            codegen::AbiFactsScope::V2ShiftLeaf,
            "AbiFacts.scope is not V2ShiftLeaf; 02 V2 inference only consumes analyzed V2ShiftLeaf facts",
            "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 shift inference requires exactly one 32-bit stack-argument read",
            std::vector<std::vector<u16>>{{8}},
            "AbiFacts.stack_arg_reads must be exactly [ebp+8]; the V2 shift closed shape does not infer other offsets",
            1, 1);
    }();
    return shape;
}

const LegacyShape& shape_v2_write() {
    static const LegacyShape shape = [] {
        return make_v2_stack_shape(
            "infer_v2_write_abi_from_facts",
            codegen::AbiFactsScope::V2WriteLeaf,
            "AbiFacts.scope is not V2WriteLeaf; 02 V2 inference only consumes analyzed V2WriteLeaf facts",
            "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 write inference requires exactly one 32-bit stack-argument read",
            std::vector<std::vector<u16>>{{8}},
            "AbiFacts.stack_arg_reads must be exactly [ebp+8]; the V2 write closed shape does not infer other offsets",
            1, 1);
    }();
    return shape;
}

const LegacyShape& shape_v2_write_read() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_v2_write_read_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V2WriteReadLeaf;
        s.scope_reason = "AbiFacts.scope is not V2WriteReadLeaf; 02 V2 write-read inference only consumes analyzed V2WriteReadLeaf facts";
        s.policy.ret = i32_eax_return();
        s.policy.ecx_role = EcxRole::NotAParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V2 write-read does not guess stack parameters"),
            ck_stack_base(codegen::StackBaseModel::EbpFrame, "AbiFacts.stack_base_model is not EbpFrame; 02 V2 write-read only infers the standard EBP-frame stack-parameter shape"),
            ck_entry_empty("AbiFacts.entry_live_in is non-empty; 02 V2 write-read does not infer register parameters (ECX this, EDX, etc.)"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02 V2 write-read does not infer address-taken/arg_area parameters"),
            ck_saved_empty("AbiFacts.saved_restored is non-empty; 02 V2 write-read does not infer callee-saved save/restore shapes"),
            ck_stack_count(2, 2, "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 write-read closed shape requires exactly two 32-bit stack-argument reads"),
            ck_stack_plain(kPlainStackArgReadReason),
            ck_stack_slots(std::vector<std::vector<u16>>{{8, 12}}, "AbiFacts.stack_arg_reads must be exactly [ebp+8] and [ebp+0Ch]; the V2 write-read closed shape does not infer other offsets"),
            ck_memory_reads_count(1, 1, "AbiFacts.memory_reads has {count} entr(y/ies); 02 V2 write-read closed shape requires exactly one 32-bit general guest memory read"),
            ck_memory_reads_valid(32, "AbiFacts.memory_reads contains a read that is not a 32-bit general guest memory read with a non-frame base"),
            ck_memory_writes_count(1, 1, "AbiFacts.memory_writes has {count} entr(y/ies); 02 V2 write-read closed shape requires exactly one 32-bit general guest memory write"),
            ck_memory_writes_valid(Reg::NONE, true, 32, "AbiFacts.memory_writes contains a write that is not a 32-bit general guest memory write with a non-frame base"),
            ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); 02 V2 write-read requires exactly one normal return"),
            ck_normal_no_tail("AbiFacts.normal_returns[0].tail_jump is true; 02 V2 write-read does not infer tail-jump/forwarder ABIs"),
            ck_normal_ret_imm(8, "AbiFacts.normal_returns[0].ret_imm_bytes is {ret_imm}; 02 V2 write-read infers Callee cleanup with ret_imm_bytes 8 (two 32-bit I32 stack parameters occupy 8 bytes) and rejects a mismatch rather than guessing"),
            ck_exit_contains(RegSet::of(Reg::EAX), "AbiFacts.exit_writes does not contain EAX; 02 V2 write-read only infers the I32/EAX return"),
            ck_exit_allowed(RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX), "AbiFacts.exit_writes contains a register outside the EAX/ECX/EDX write set of the V2 write-read closed scope"),
        };
        return s;
    }();
    return shape;
}

const LegacyShape& shape_v2_this() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_v2_this_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V2ThisLeaf;
        s.scope_reason = "AbiFacts.scope is not V2ThisLeaf; 02 V2 thiscall inference only consumes analyzed V2ThisLeaf facts";
        s.policy.ret = i32_eax_return();
        s.policy.ecx_role = EcxRole::ThisParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V2 thiscall does not guess stack parameters"),
            ck_stack_base(codegen::StackBaseModel::EbpFrame, "AbiFacts.stack_base_model is not EbpFrame; 02 V2 thiscall only infers the standard EBP-frame stack-parameter shape"),
            ck_entry_equals(RegSet::of(Reg::ECX), "AbiFacts.entry_live_in is not exactly {ECX}; 02 V2 thiscall infers ECX this and rejects missing this or extra register parameters"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02 V2 thiscall does not infer address-taken/arg_area parameters"),
            ck_saved_empty("AbiFacts.saved_restored is non-empty; 02 V2 thiscall does not infer callee-saved save/restore shapes"),
            ck_stack_count(2, 2, "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 thiscall closed shape requires exactly two 32-bit stack-argument reads"),
            ck_stack_plain(kPlainStackArgReadReason),
            ck_stack_slots(std::vector<std::vector<u16>>{{8, 12}}, "AbiFacts.stack_arg_reads must be exactly [ebp+8] and [ebp+0Ch]; the V2 thiscall closed shape does not infer other offsets"),
            ck_memory_reads_count(0, 0, "AbiFacts.memory_reads is non-empty; the V2 thiscall closed shape has no general guest memory reads"),
            ck_memory_writes_count(2, 2, "AbiFacts.memory_writes has {count} entr(y/ies); the V2 thiscall closed shape requires exactly two 32-bit ECX-based guest memory writes"),
            ck_memory_writes_valid(Reg::ECX, false, 32, "AbiFacts.memory_writes contains a write that is not a 32-bit guest write based on the ECX this pointer"),
            ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); 02 V2 thiscall requires exactly one normal return"),
            ck_normal_no_tail("AbiFacts.normal_returns[0].tail_jump is true; 02 V2 thiscall does not infer tail-jump/forwarder ABIs"),
            ck_normal_ret_imm(8, "AbiFacts.normal_returns[0].ret_imm_bytes is {ret_imm}; 02 V2 thiscall infers Callee cleanup with ret_imm_bytes 8 (two 32-bit I32 stack parameters occupy 8 bytes) and rejects a mismatch rather than guessing"),
            ck_exit_contains(RegSet::of(Reg::EAX), "AbiFacts.exit_writes does not contain EAX; 02 V2 thiscall only infers the I32/EAX return"),
            ck_exit_allowed(RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX), "AbiFacts.exit_writes contains a register outside the EAX/ECX/EDX write set of the V2 thiscall closed scope"),
        };
        return s;
    }();
    return shape;
}

const LegacyShape& shape_v2_fastcall() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_v2_fastcall_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V2FastcallLeaf;
        s.scope_reason = "AbiFacts.scope is not V2FastcallLeaf; 02 V2 fastcall inference only consumes analyzed V2FastcallLeaf facts";
        s.policy.ret = i32_eax_return();
        s.policy.ecx_role = EcxRole::RegisterParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V2 fastcall does not guess parameters"),
            ck_stack_base(codegen::StackBaseModel::NoStackAccess, "AbiFacts.stack_base_model is not NoStackAccess; the V2 fastcall closed scope is frameless with no stack access"),
            ck_entry_equals(RegSet::of(Reg::ECX), "AbiFacts.entry_live_in is not exactly {ECX}; V2 single-ECX probe inference treats ECX as the one Register ECX parameter and rejects missing or extra register parameters"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); V2 fastcall does not infer address-taken/arg_area parameters"),
            ck_stack_count(0, 0, "AbiFacts.stack_arg_reads is non-empty; the V2 fastcall closed scope has no stack parameters"),
            ck_memory_empty("AbiFacts has guest memory reads/writes; the V2 fastcall closed scope has no guest memory"),
            ck_saved_empty("AbiFacts.saved_restored is non-empty; V2 fastcall does not infer callee-saved save/restore shapes"),
            ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); V2 fastcall requires exactly one normal return"),
            ck_normal_no_tail("AbiFacts.normal_returns[0].tail_jump is true; V2 fastcall does not infer tail-jump/forwarder ABIs"),
            ck_normal_ret_imm(0, "AbiFacts.normal_returns[0].ret_imm_bytes is {ret_imm}; V2 fastcall infers Caller cleanup with ret_imm_bytes 0 and rejects a nonzero ret imm rather than guessing"),
            ck_exit_contains(RegSet::of(Reg::EAX), "AbiFacts.exit_writes does not contain EAX; V2 fastcall only infers the I32/EAX return"),
            ck_exit_allowed(RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX), "AbiFacts.exit_writes contains a register outside the EAX/ECX/EDX write set of the V2 fastcall closed scope"),
        };
        return s;
    }();
    return shape;
}

const LegacyShape& shape_v2_i64() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_v2_i64_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V2I64Leaf;
        s.scope_reason = "AbiFacts.scope is not V2I64Leaf; 02 V2 I64 inference only consumes analyzed V2 I64 straight-line facts";
        s.policy.ret = i64_edx_eax_return();
        s.policy.ecx_role = EcxRole::NotAParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V2 I64 does not guess stack parameters"),
            ck_stack_base(codegen::StackBaseModel::EbpFrame, "AbiFacts.stack_base_model is not EbpFrame; 02 V2 I64 only infers the standard EBP-frame stack-parameter shape"),
            ck_entry_empty("AbiFacts.entry_live_in is non-empty; 02 V2 I64 does not infer register parameters (ECX this, EDX, etc.)"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02 V2 I64 does not infer address-taken/arg_area parameters"),
            ck_stack_count(1, 1, "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V2 I64 closed shape requires exactly one 32-bit stack-argument read"),
            ck_stack_plain(kPlainStackArgReadReason),
            ck_stack_slots(std::vector<std::vector<u16>>{{8}}, "AbiFacts.stack_arg_reads must be exactly [ebp+8]; 02 V2 I64 closed shape does not infer other offsets"),
            ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); 02 V2 I64 requires exactly one normal return"),
            ck_normal_no_tail("AbiFacts.normal_returns contains a tail jump; 02 V2 I64 does not infer tail-jump/forwarder ABIs"),
            ck_normal_ret_imm(0, "AbiFacts.normal_returns contains a non-zero ret imm; 02 V2 I64 infers only plain-ret Caller cleanup (cdecl)"),
            ck_exit_contains(RegSet::of(Reg::EAX).with(Reg::EDX), "AbiFacts.exit_writes does not contain both EAX and EDX; 02 V2 I64 only infers the EDX:EAX / I64 return"),
            ck_saved_valid({"AbiFacts.saved_restored contains a register that is not one of the V2 I64 callee-saved registers ESI/EDI", kSavedNoRestoreReason, kSavedInExitWritesReason, kSavedDuplicateReason, "AbiFacts.saved_restored contains more than the two V2 I64 callee-saved registers"}),
        };
        return s;
    }();
    return shape;
}

const LegacyShape& shape_v2_fp() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_v2_fp_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V2FpLeaf;
        s.scope_reason = "AbiFacts.scope is not V2FpLeaf; 02 V2 FP inference only consumes analyzed V2 FP straight-line facts";
        s.policy.ret = f64_st0_return();
        s.policy.ecx_role = EcxRole::NotAParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V2 FP does not guess stack parameters"),
            ck_stack_base(codegen::StackBaseModel::EbpFrame, "AbiFacts.stack_base_model is not EbpFrame; 02 V2 FP only infers the standard EBP-frame stack-parameter shape"),
            ck_entry_empty("AbiFacts.entry_live_in is non-empty; 02 V2 FP does not infer register parameters (ECX this, EDX, ST0, etc.)"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02 V2 FP does not infer address-taken/arg_area parameters"),
            ck_saved_empty("AbiFacts.saved_restored is non-empty; the V2 FP closed scope has no callee-saved save/restore and does not infer it"),
            ck_flags_read_zero("AbiFacts.flags_read is non-zero; the V2 FP closed scope has no flag consumer"),
            ck_stack_plain("AbiFacts.stack_arg_reads contains a read that is not a plain 32-bit EBP-relative [ebp+8] stack-argument read", true, true, 8, true, "AbiFacts.stack_arg_reads contains more than one read-before-write [ebp+8] parameter read; 02 V2 FP infers exactly one I32 stack parameter"),
            ck_stack_rbr_at_least(1, "AbiFacts.stack_arg_reads has no read-before-write [ebp+8] entry; the V2 FP scope requires one I32 stack parameter"),
            ck_normal_count(1, 1, "AbiFacts.normal_returns has {count} entr(y/ies); 02 V2 FP requires exactly one normal return"),
            ck_normal_no_tail("AbiFacts.normal_returns contains a tail jump; 02 V2 FP does not infer tail-jump/forwarder ABIs"),
            ck_normal_ret_imm(0, "AbiFacts.normal_returns contains a non-zero ret imm; 02 V2 FP infers only plain-ret Caller cleanup (cdecl)"),
            ck_exit_contains(RegSet::of(Reg::ST0), "AbiFacts.exit_writes does not contain ST0; 02 V2 FP only infers the F64/ST0 return"),
            ck_exit_allowed(RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX).with(Reg::ST0), "AbiFacts.exit_writes contains a location outside the V2 FP closed scope's allowed writes EAX/ECX/EDX/ST0"),
        };
        return s;
    }();
    return shape;
}

const LegacyShape& shape_v3() {
    static const LegacyShape shape = [] {
        LegacyShape s;
        s.function_name = "infer_v3_cfg_abi_from_facts";
        s.scope = codegen::AbiFactsScope::V3CfgLeaf;
        s.scope_reason = "AbiFacts.scope is not V3CfgLeaf; 02 V3 inference only consumes analyzed V3 CFG facts";
        s.policy.ret = i32_eax_return();
        s.policy.ecx_role = EcxRole::NotAParameter;
        s.policy.checks = {
            ck_frame_known("AbiFacts.frame_unknown is true; the frame/parameter base is not analyzed, so 02 V3 does not guess stack parameters"),
            ck_stack_base(codegen::StackBaseModel::EbpFrame, "AbiFacts.stack_base_model is not EbpFrame; 02 V3 only infers the standard EBP-frame stack-parameter shape"),
            ck_entry_empty("AbiFacts.entry_live_in is non-empty; 02 V3 does not infer register parameters (ECX this, EDX, etc.)"),
            ck_arg_address_taken_empty("AbiFacts.arg_address_taken has {count} entr(y/ies); 02 V3 does not infer address-taken/arg_area parameters"),
            ck_stack_count(3, 3, "AbiFacts.stack_arg_reads has {count} entr(y/ies); 02 V3 closed shape requires exactly three 32-bit stack-argument reads"),
            ck_stack_plain(kPlainStackArgReadReason),
            ck_stack_slots(std::vector<std::vector<u16>>{{8, 12, 16}}, "AbiFacts.stack_arg_reads must be exactly [ebp+8], [ebp+0Ch] and [ebp+10h]; the V3 closed shape does not infer other offsets"),
            ck_normal_count(2, 2, "AbiFacts.normal_returns has {count} entr(y/ies); 02 V3 requires exactly two normal returns"),
            ck_normal_shape(0, "AbiFacts.normal_returns contains a tail jump; 02 V3 does not infer tail-jump/forwarder ABIs", "AbiFacts.normal_returns contains a non-zero ret imm; 02 V3 infers only plain-ret Caller cleanup (cdecl)"),
            ck_exit_contains(RegSet::of(Reg::EAX), "AbiFacts.exit_writes does not contain EAX; 02 V3 only infers the I32/EAX return"),
            ck_saved_valid({"AbiFacts.saved_restored contains a register that is not one of the V3 callee-saved registers ESI/EDI", kSavedNoRestoreReason, kSavedInExitWritesReason, kSavedDuplicateReason, "AbiFacts.saved_restored contains more than the two V3 callee-saved registers"}),
        };
        return s;
    }();
    return shape;
}

// Shared behavior-preserving wrapper. Identity/scope defense first (the
// legacy diagnostics), then evidence + static policy through the generic
// inference; the structured failure is wrapped into the existing Diagnostic.
bool infer_legacy_abi(const codegen::AbiFacts& facts, guest_ea function_ea,
                      const LegacyShape& shape, GuestAbi* out,
                      Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        std::string(shape.function_name) +
                            " requires a non-null output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                std::string(shape.function_name) +
                    " requires a non-zero function EA; 0 is the reserved null "
                    "guest_fn32",
                function_ea));
    }
    if (facts.scope != shape.scope) {
        return fail(diagnostic,
                    make_diagnostic("facts_scope", shape.scope_reason,
                                    function_ea));
    }

    const AbiEvidence evidence = abi_evidence_from_facts(facts);
    AbiInferenceError error;
    GuestAbi result;
    if (!infer_guest_abi(evidence, shape.policy, &result, &error)) {
        return fail(diagnostic,
                    make_diagnostic(error.form, error.reason, function_ea));
    }
    *out = std::move(result);
    return true;
}

}  // namespace

// 02-product-binding generic facts adapter: structural mapping only. The
// call_sites / frame_local_aliases / return_outputs / eh_region facts are
// deliberately not mapped (call clobber is not ABI evidence; a call-only EAX
// must not look like an I32/EAX return).
AbiEvidence abi_evidence_from_facts(const codegen::AbiFacts& facts) {
    AbiEvidence evidence;
    evidence.stack_base_model = facts.stack_base_model;
    evidence.frame_known = !facts.frame_unknown;
    evidence.entry_live_in = facts.entry_live_in;
    evidence.exit_writes = facts.exit_writes;
    evidence.normal_returns = facts.normal_returns;
    evidence.stack_arg_reads = facts.stack_arg_reads;
    evidence.arg_address_taken = facts.arg_address_taken;
    evidence.saved_restored = facts.saved_restored;
    evidence.memory_reads = facts.memory_reads;
    evidence.memory_writes = facts.memory_writes;
    evidence.flags_read = facts.flags_read;
    return evidence;
}

bool infer_generic_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, EcxRole ecx_role,
                                  GuestAbi* out, Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        "infer_generic_abi_from_facts requires a non-null "
                        "output pointer",
                        function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic(
                "function_ea",
                "infer_generic_abi_from_facts requires a non-zero function EA; "
                "0 is the reserved null guest_fn32",
                function_ea));
    }
    // Generic adapter: no facts.scope dispatch, no EA/name/byte selector.
    const AbiEvidence evidence = abi_evidence_from_facts(facts);
    AbiInferenceError error;
    GuestAbi result;
    if (!infer_guest_abi(evidence, make_shared_cfg_abi_policy(ecx_role),
                         &result, &error)) {
        return fail(diagnostic,
                    make_diagnostic(error.form, error.reason, function_ea));
    }
    *out = std::move(result);
    return true;
}

bool infer_guest_abi(const AbiEvidence& evidence,
                     const AbiInferencePolicy& policy, GuestAbi* out,
                     AbiInferenceError* error) {
    if (out == nullptr) {
        return fail_error(error, "abi_result",
                          "infer_guest_abi requires a non-null output pointer");
    }
    for (const AbiInferenceCheck& check : policy.checks) {
        if (!eval_check(check, evidence, error)) {
            return false;
        }
    }
    if (evidence.normal_returns.empty()) {
        return fail_error(error, "facts_normal_returns",
                          "AbiEvidence.normal_returns is empty; an ABI "
                          "requires at least one normal return");
    }

    GuestAbi result;
    result.id = kUnknownAbi;  // FunctionTable assigns the real AbiId.
    result.arg_area_mode = ArgAreaMode::Direct;

    const bool has_ecx_param =
        policy.ecx_role == EcxRole::RegisterParameter ||
        policy.ecx_role == EcxRole::ThisParameter;
    if (policy.ecx_role == EcxRole::ThisParameter) {
        result.this_loc.kind = Location::Kind::Reg;
        result.this_loc.reg = Reg::ECX;
    }
    result.this_unused = !evidence.entry_live_in.contains(Reg::ECX);

    // Stack parameters are the distinct read-before-write stack slots in
    // ascending address order (the policy has already accepted the layout).
    // Design 02 §2.4.3: Location::stack_off is the read's real EBP
    // displacement relative to the first stack-argument slot, which the stack
    // base model frames. This slice models only the standard EBP frame, where
    // arg0 is [ebp+8]; holes between read slots stay holes (they are not
    // compacted to i*4), and stack_arg_bytes comes from the highest read end,
    // not from the parameter count.
    constexpr u32 kStandardEbpArg0Offset = 8;
    std::vector<u32> stack_disps;
    stack_disps.reserve(evidence.stack_arg_reads.size());
    u32 max_read_end = 0;
    for (const codegen::StackArgRead& read : evidence.stack_arg_reads) {
        if (read.written_before_read) {
            continue;
        }
        if (evidence.stack_base_model != codegen::StackBaseModel::EbpFrame) {
            return fail_error(
                error, "facts_stack_base_model",
                "AbiEvidence.stack_arg_reads contains a stack-argument read "
                "but the stack base model is not the standard EBP frame; the "
                "first stack-argument slot is not framed, so 02 does not "
                "guess stack offsets");
        }
        if (!read.ebp_relative || read.ebp_disp < kStandardEbpArg0Offset) {
            return fail_error(
                error, "facts_stack_arg_slots",
                "AbiEvidence.stack_arg_reads contains a read that is not an "
                "EBP-relative slot at or above the first stack-argument slot "
                "[ebp+8]; 02 does not guess stack arguments");
        }
        stack_disps.push_back(read.ebp_disp);
        // Design 02 §2.4.3: a read range's end is its EBP displacement plus
        // its width, rounded up to a 4-byte stack slot.
        const u32 width_bytes =
            (static_cast<u32>(read.width_bits) + 7u) / 8u;
        u32 read_end = read.ebp_disp + width_bytes;
        read_end = (read_end + 3u) & ~3u;
        if (read_end > max_read_end) {
            max_read_end = read_end;
        }
    }
    std::sort(stack_disps.begin(), stack_disps.end());
    stack_disps.erase(std::unique(stack_disps.begin(), stack_disps.end()),
                      stack_disps.end());

    result.params.clear();
    result.params.reserve((has_ecx_param ? 1u : 0u) + stack_disps.size());
    if (has_ecx_param) {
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
        param.is_this = policy.ecx_role == EcxRole::ThisParameter;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    const u16 stack_param_base = has_ecx_param ? 1 : 0;
    for (std::size_t i = 0; i < stack_disps.size(); ++i) {
        GuestParam param;
        param.index = static_cast<u16>(stack_param_base + i);
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off =
            static_cast<u16>(stack_disps[i] - kStandardEbpArg0Offset);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        result.params.push_back(param);
    }
    result.params_count = static_cast<u16>(result.params.size());

    result.ret = policy.ret;

    const u16 ret_imm =
        evidence.normal_returns.empty()
            ? 0
            : evidence.normal_returns[0].ret_imm_bytes;
    bool unique_ret = true;
    for (const codegen::NormalReturn& normal_return :
         evidence.normal_returns) {
        if (normal_return.ret_imm_bytes != ret_imm) {
            unique_ret = false;
        }
    }
    if (!unique_ret) {
        return fail_error(error, "facts_ret_imm_bytes",
                          "AbiEvidence.normal_returns has conflicting ret imm "
                          "values; cleanup metadata needs one unique ret imm");
    }
    // Design 02 §2.4.3: stack_arg_bytes = max_read_end - arg0_offset. It is
    // the byte span from the first stack-argument slot to the highest read
    // end (4-byte aligned); holes and unread slots inside the span still
    // count. It is not the number of parameter slots times 4.
    const u32 stack_arg_bytes =
        stack_disps.empty() ? 0u : max_read_end - kStandardEbpArg0Offset;
    if (ret_imm != 0 && static_cast<u32>(ret_imm) != stack_arg_bytes) {
        return fail_error(
            error, "facts_ret_imm_bytes",
            "Callee cleanup ret_imm " + std::to_string(ret_imm) +
                " does not equal the stack-argument bytes " +
                std::to_string(stack_arg_bytes) +
                " (max read end minus the [ebp+8] arg0 offset; the ABI "
                "cleanup is derived from the inferred stack-argument area, "
                "not guessed)");
    }
    result.cleanup.owner =
        ret_imm == 0 ? CleanupOwner::Caller : CleanupOwner::Callee;
    result.cleanup.ret_imm_bytes = ret_imm;
    result.cleanup.unique_ret = unique_ret;
    result.cleanup.normal_ret_count =
        static_cast<u8>(evidence.normal_returns.size());
    result.writes = evidence.exit_writes;

    *out = std::move(result);
    return true;
}

AbiInferencePolicy make_shared_cfg_abi_policy(EcxRole ecx_role) {
    AbiInferencePolicy policy;
    policy.ret = i32_eax_return();
    policy.ecx_role = ecx_role;
    policy.checks = {
        ck_frame_known("the generic CFG facts do not have a known EBP frame"),
        ck_stack_base(codegen::StackBaseModel::EbpFrame,
                      "the generic CFG facts are not the standard EBP frame"),
        ecx_role == EcxRole::NotAParameter
            ? ck_entry_empty("the generic CFG policy with no ECX parameter "
                             "requires an empty entry live-in set")
            : ck_entry_equals(
                  RegSet::of(Reg::ECX),
                  "the generic CFG policy with an ECX parameter requires "
                  "entry_live_in == {ECX}"),
        ck_arg_address_taken_empty(
            "the generic CFG policy does not infer address-taken/arg-area "
            "parameters"),
        ck_stack_plain(
            "AbiEvidence.stack_arg_reads contains a read that is not a plain "
            "32-bit read-before-write EBP-relative stack argument"),
        ck_normal_no_tail("AbiEvidence.normal_returns contains a tail jump; "
                          "the generic CFG policy does not infer tail-jump/"
                          "forwarder ABIs"),
        ck_exit_contains(RegSet::of(Reg::EAX),
                         "AbiEvidence.exit_writes does not contain EAX; the "
                         "generic CFG policy uses the I32/EAX return "
                         "contract"),
        [&] {
            AbiInferenceCheck saved = ck_saved_valid(
                {"AbiEvidence.saved_restored contains a register outside "
                 "the x86 callee-saved EBX/ESI/EDI set",
                 kSavedNoRestoreReason, kSavedInExitWritesReason,
                 kSavedDuplicateReason,
                 "AbiEvidence.saved_restored contains more than the three "
                 "callee-saved EBX/ESI/EDI registers"});
            saved.saved_allowed = RegSet::of(Reg::EBX)
                                      .with(Reg::ESI)
                                      .with(Reg::EDI);
            saved.max_saved_count = 3;
            return saved;
        }(),
    };
    return policy;
}

bool infer_leaf_abi_from_facts(const codegen::AbiFacts& facts,
                               guest_ea function_ea, GuestAbi* out,
                               Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v1(), out, diagnostic);
}

bool infer_v2_simple_frame_abi_from_facts(const codegen::AbiFacts& facts,
                                          guest_ea function_ea, GuestAbi* out,
                                          Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_simple(), out,
                            diagnostic);
}

bool infer_v2_memory_abi_from_facts(const codegen::AbiFacts& facts,
                                    guest_ea function_ea, GuestAbi* out,
                                    Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_memory(), out,
                            diagnostic);
}

bool infer_v2_flag_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, GuestAbi* out,
                                  Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_flag(), out,
                            diagnostic);
}

bool infer_v2_shift_abi_from_facts(const codegen::AbiFacts& facts,
                                   guest_ea function_ea, GuestAbi* out,
                                   Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_shift(), out,
                            diagnostic);
}

bool infer_v2_fp_abi_from_facts(const codegen::AbiFacts& facts,
                                guest_ea function_ea, GuestAbi* out,
                                Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_fp(), out,
                            diagnostic);
}

bool infer_v2_i64_abi_from_facts(const codegen::AbiFacts& facts,
                                 guest_ea function_ea, GuestAbi* out,
                                 Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_i64(), out,
                            diagnostic);
}

bool infer_v2_write_abi_from_facts(const codegen::AbiFacts& facts,
                                   guest_ea function_ea, GuestAbi* out,
                                   Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_write(), out,
                            diagnostic);
}

bool infer_v2_write_read_abi_from_facts(const codegen::AbiFacts& facts,
                                        guest_ea function_ea, GuestAbi* out,
                                        Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_write_read(), out,
                            diagnostic);
}

bool infer_v2_this_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, GuestAbi* out,
                                  Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_this(), out,
                            diagnostic);
}

bool infer_v2_fastcall_abi_from_facts(const codegen::AbiFacts& facts,
                                      guest_ea function_ea, GuestAbi* out,
                                      Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v2_fastcall(), out,
                            diagnostic);
}

bool infer_v3_cfg_abi_from_facts(const codegen::AbiFacts& facts,
                                 guest_ea function_ea, GuestAbi* out,
                                 Diagnostic* diagnostic) {
    return infer_legacy_abi(facts, function_ea, shape_v3(), out, diagnostic);
}

}  // namespace age::engine::abi
