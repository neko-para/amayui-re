// Module 02: generic ABI inference over interface evidence and data policy.
//
// See abi_inference.h for the evidence/policy contract, the inferred fields,
// the diagnostics, and the failure/output semantics. The derivation is one
// generic function and contains no ABI-name/scope/capability branch. The
// former probe-only per-shape wrappers were removed in R4b-1a.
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

AbiInferenceCheck ck_stack_base_in(
    std::vector<codegen::StackBaseModel> models, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::StackBaseModelIn;
    check.stack_base_models = std::move(models);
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

AbiInferenceCheck ck_normal_no_tail(std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::NormalReturnNoTailJump;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_exit_contains(RegSet regs, std::string reason) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::ExitWritesContains;
    check.regs = regs;
    check.reason = std::move(reason);
    return check;
}

AbiInferenceCheck ck_saved_valid(std::vector<std::string> messages) {
    AbiInferenceCheck check;
    check.kind = AbiInferenceCheck::Kind::SavedRestoredValid;
    check.messages = std::move(messages);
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
        case Kind::StackBaseModelIn: {
            bool accepted = false;
            for (codegen::StackBaseModel model : check.stack_base_models) {
                if (evidence.stack_base_model == model) {
                    accepted = true;
                    break;
                }
            }
            if (!accepted) {
                return fail_error(error, "facts_stack_base_model",
                                  format_reason(check.reason));
            }
            return true;
        }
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

constexpr const char* kSavedNoRestoreReason =
    "AbiFacts.saved_restored entry has no restore site";
constexpr const char* kSavedInExitWritesReason =
    "AbiFacts.saved_restored lists a saved/restored register in exit_writes; a saved/restored callee-saved register is not a callee clobber";
constexpr const char* kSavedDuplicateReason =
    "AbiFacts.saved_restored contains a duplicate register";

// WORKAROUND: facts.exit_writes is the explicit non-call write set, so a
// function whose every normal return exposes EAX only as an opaque call
// result has EAX in return_defs/return_outputs but not in exit_writes. Accept
// exactly that fact combination: every normal return must have an EAX
// return_outputs entry and every such entry must be fully defined and
// CallResult. A missing normal-return path, an explicit EAX write, a mixed
// source, or absent return outputs does not qualify.
bool normal_returns_eax_from_call_result(const codegen::AbiFacts& facts) {
    if (facts.normal_returns.empty() || facts.return_outputs.empty()) {
        return false;
    }
    for (const codegen::NormalReturn& normal_return : facts.normal_returns) {
        bool found = false;
        for (const codegen::ReturnOutputFact& output : facts.return_outputs) {
            if (output.ret_ea != normal_return.ea ||
                output.reg != Reg::EAX) {
                continue;
            }
            found = true;
            if (!output.fully_defined ||
                output.source != codegen::ReturnSourceKind::CallResult) {
                return false;
            }
        }
        if (!found) {
            return false;
        }
    }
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

bool select_ecx_role_from_facts(const codegen::AbiFacts& facts,
                                guest_ea function_ea, EcxRole* role,
                                Diagnostic* diagnostic) {
    if (role == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(
                        "abi_result",
                        "select_ecx_role_from_facts requires a non-null "
                        "output pointer",
                        function_ea));
    }
    if (facts.entry_live_in.mask() == 0) {
        *role = EcxRole::NotAParameter;
        return true;
    }
    if (facts.entry_live_in == RegSet::of(Reg::ECX)) {
        *role = EcxRole::ThisParameter;
        return true;
    }
    return fail(
        diagnostic,
        make_diagnostic(
            "facts_ecx_role",
            "AbiFacts.entry_live_in is a non-empty set other than {ECX} (mask " +
                std::to_string(facts.entry_live_in.mask()) +
                "); the facts-auto ECX role selector does not guess This/"
                "Register parameters",
            function_ea));
}

bool infer_generic_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, EcxRole ecx_role,
                                  GuestAbi* out, Diagnostic* diagnostic,
                                  bool allow_tail_jump) {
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
    const bool has_tail_jump =
        std::any_of(facts.normal_returns.begin(), facts.normal_returns.end(),
                    [](const codegen::NormalReturn& normal_return) {
                        return normal_return.tail_jump;
                    });
    AbiEvidence evidence = abi_evidence_from_facts(facts);
    bool call_result_eax_workaround = false;
    if (allow_tail_jump && has_tail_jump) {
        // WORKAROUND: a direct tail-jump function has no explicit EAX write in
        // its own body. The project's default I32/EAX convention is used for
        // the tail-return value until the target ABI is modeled.
        evidence.exit_writes.add(Reg::EAX);
    } else if (!evidence.exit_writes.contains(Reg::EAX) &&
               normal_returns_eax_from_call_result(facts)) {
        // WORKAROUND: canonical exit_writes excludes call results, but every
        // normal return's EAX is a fully defined call result. Temporarily add
        // EAX so the shared I32/EAX policy accepts the interface; the inferred
        // ABI writes are restored to the canonical exit_writes below.
        evidence.exit_writes.add(Reg::EAX);
        call_result_eax_workaround = true;
    }
    AbiInferenceError error;
    GuestAbi result;
    if (!infer_guest_abi(
            evidence,
            make_shared_cfg_abi_policy(ecx_role,
                                       allow_tail_jump && has_tail_jump),
            &result, &error)) {
        return fail(diagnostic,
                    make_diagnostic(error.form, error.reason, function_ea));
    }
    if (call_result_eax_workaround) {
        // WORKAROUND: keep AbiFacts.writes equal to the canonical
        // facts.exit_writes (no call-result EAX), so generation-side
        // exit_writes == ABI writes stays satisfied.
        result.writes = facts.exit_writes;
    }
    *out = std::move(result);
    return true;
}

bool infer_generic_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, EcxRolePolicy policy,
                                  EcxRole fixed_role, GuestAbi* out,
                                  Diagnostic* diagnostic,
                                  bool allow_tail_jump) {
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
    EcxRole role = fixed_role;
    if (policy == EcxRolePolicy::AutoFromFacts) {
        if (!select_ecx_role_from_facts(facts, function_ea, &role,
                                        diagnostic)) {
            return false;
        }
    }
    return infer_generic_abi_from_facts(facts, function_ea, role, out,
                                        diagnostic, allow_tail_jump);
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

AbiInferencePolicy make_shared_cfg_abi_policy(EcxRole ecx_role,
                                              bool allow_tail_jump) {
    AbiInferencePolicy policy;
    policy.ret = i32_eax_return();
    policy.ecx_role = ecx_role;
    policy.checks = {
        ck_frame_known(
            "the generic CFG facts do not have a known frame model (standard "
            "EBP/EH frame or proven no-stack frameless leaf)"),
        ck_stack_base_in(
            {codegen::StackBaseModel::EbpFrame,
             codegen::StackBaseModel::NoStackAccess},
            "the generic CFG facts are not a supported frame model (standard "
            "EBP/EH frame or proven no-stack frameless leaf)"),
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
    };
    if (!allow_tail_jump) {
        policy.checks.push_back(ck_normal_no_tail(
            "AbiEvidence.normal_returns contains a tail jump; the generic CFG "
            "policy does not infer tail-jump/forwarder ABIs"));
    }
    policy.checks.push_back(ck_exit_contains(
        RegSet::of(Reg::EAX),
        "AbiEvidence.exit_writes does not contain EAX; the generic CFG policy "
        "uses the I32/EAX return contract"));
    AbiInferenceCheck saved = ck_saved_valid(
        {"AbiEvidence.saved_restored contains a register outside the x86 "
         "callee-saved EBX/ESI/EDI set",
         kSavedNoRestoreReason, kSavedInExitWritesReason,
         kSavedDuplicateReason,
         "AbiEvidence.saved_restored contains more than the three "
         "callee-saved EBX/ESI/EDI registers"});
    saved.saved_allowed =
        RegSet::of(Reg::EBX).with(Reg::ESI).with(Reg::EDI);
    saved.max_saved_count = 3;
    policy.checks.push_back(saved);
    return policy;
}

}  // namespace age::engine::abi
