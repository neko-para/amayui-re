// Shared generation-entry validators (M1b-1a shared validator/data layer).
// See the header comment for the contract: one implementation of the call-plan,
// frame/EH plan and emitter-support checks plus the validation-failure mapping,
// addressed by guest function EA rather than 02 FunctionEntry.
#include "codegen/function_validation.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/diagnostic_util.h"
#include "codegen/emit_util.h"
#include "codegen/generation_validation.h"
#include "codegen/operand_shape.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "eh/eh_emit_plan.h"
#include "threads/frame_plan.h"

namespace age::engine::codegen {
namespace {

using detail::fail;
using detail::make_diag;

constexpr const char* kFormUnsupported = "gen.form_unsupported";

bool same_arg(const CallArgSource& plan_arg, const CallArgFact& site_arg) {
    if (plan_arg.push_ea != site_arg.source_ea) {
        return false;
    }
    if (plan_arg.kind == CallArgSource::Kind::Gpr) {
        return site_arg.kind == CallArgFact::Kind::Gpr &&
               static_cast<u8>(plan_arg.gpr) ==
                   static_cast<u8>(site_arg.gpr);
    }
    if (plan_arg.kind == CallArgSource::Kind::Imm32) {
        return site_arg.kind == CallArgFact::Kind::Imm32 &&
               plan_arg.imm == site_arg.imm;
    }
    if (plan_arg.kind == CallArgSource::Kind::StackArg) {
        return site_arg.kind == CallArgFact::Kind::StackArg &&
               plan_arg.stack_disp == site_arg.stack_disp;
    }
    // Kind::Reg is not a push source and is checked separately; no other
    // source kind may match a push argument.
    return false;
}

bool frame_plan_required(const FunctionAnalysis& analysis,
                         guest_ea* first_site) {
    const FunctionFacts& facts = analysis.facts;
    for (const FrameAccessFact& access : facts.frame_accesses) {
        if (!frame_access_requires_plan(access)) {
            continue;
        }
        if (first_site != nullptr) {
            *first_site = access.source_ea;
        }
        return true;
    }
    if (!facts.lea_facts.empty()) {
        if (first_site != nullptr) {
            *first_site = facts.lea_facts.front().site_ea;
        }
        return true;
    }
    return false;
}

bool materialized_slot_covers_point(const threads::FramePlan& plan,
                                    std::int32_t disp,
                                    bool require_esp_capture) {
    for (const threads::FrameSlot& slot : plan.materialized) {
        if (slot.size_bytes == 0) {
            continue;
        }
        const std::int64_t slot_lo = slot.ebp_disp;
        const std::int64_t slot_hi =
            slot_lo + static_cast<std::int64_t>(slot.size_bytes);
        if (slot_lo <= static_cast<std::int64_t>(disp) &&
            static_cast<std::int64_t>(disp) < slot_hi) {
            if (!require_esp_capture ||
                slot.purpose == threads::FrameSlotPurpose::EspCapture) {
                return true;
            }
        }
    }
    return false;
}

bool materialized_slots_cover_range(const threads::FramePlan& plan,
                                    std::int64_t lo, std::int64_t hi) {
    if (hi <= lo) {
        return false;
    }
    std::vector<std::pair<std::int64_t, std::int64_t>> spans;
    for (const threads::FrameSlot& slot : plan.materialized) {
        if (slot.size_bytes == 0) {
            continue;
        }
        const std::int64_t slot_lo = slot.ebp_disp;
        const std::int64_t slot_hi =
            slot_lo + static_cast<std::int64_t>(slot.size_bytes);
        spans.emplace_back(slot_lo, slot_hi);
    }
    std::sort(spans.begin(), spans.end());
    std::int64_t cursor = lo;
    for (const auto& [span_lo, span_hi] : spans) {
        if (span_hi <= cursor) {
            continue;
        }
        if (span_lo > cursor) {
            break;
        }
        cursor = std::max(cursor, span_hi);
        if (cursor >= hi) {
            return true;
        }
    }
    return cursor >= hi;
}

bool eh_plan_required(const FunctionAnalysis& analysis) {
    const FunctionFacts& facts = analysis.facts;
    const EhRegionFacts& region = facts.eh_region;
    if (region.has_eh_frame_prologue) {
        return true;
    }
    if (!region.excluded_ranges.empty() || !analysis.excluded_ranges.empty()) {
        return true;
    }
    if (!facts.segment_accesses.empty()) {
        return true;
    }
    if (facts.prologue_setup_writes.mask() != 0) {
        return true;
    }
    const EhFramePrologueFacts& prologue = region.prologue;
    if (prologue.push_minus_one_ea != 0 || prologue.push_handler_ea != 0 ||
        prologue.handler_push_imm != 0 || prologue.fs0_read_ea != 0 ||
        prologue.fs0_push_ea != 0 || prologue.node_lea_ea != 0 ||
        prologue.fs0_write_ea != 0 || prologue.esp_capture_ea != 0 ||
        prologue.node_ebp_disp != 0 || prologue.esp_capture_ebp_disp != 0) {
        return true;
    }
    for (const CallSiteFact& site : facts.call_sites) {
        if (site.in_eh_funclet) {
            return true;
        }
    }
    return false;
}

bool analysis_has_insn(const FunctionAnalysis& analysis, guest_ea ea) {
    for (const ValidatedInsn& insn : analysis.insns) {
        if (insn.insn.ea == ea) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool frame_access_requires_plan(const FrameAccessFact& access) {
    if (access.fail_closed || access.dynamic_address || access.has_index ||
        access.has_envelope) {
        return true;
    }
    if (access.resolution != FrameAccessResolution::Fixed) {
        return true;
    }
    switch (access.kind) {
        case FrameAccessKind::AddressFormed:
        case FrameAccessKind::EspCapture:
        case FrameAccessKind::EspRelative:
            return true;
        case FrameAccessKind::Read:
        case FrameAccessKind::Write:
        case FrameAccessKind::ReadModifyWrite:
            return false;
    }
    return true;
}

// Generic emitter-support predicate over canonical analysis facts. These are
// the forms the current CfgEmitter cannot lower correctly even when a
// FramePlan/EhEmitPlan is supplied: silently dropped body pushes, 16-bit test
// with only 32-bit flag lowering, guest ESP/EBP value references with no host
// local, LEA/FS lowering, read-modify-write/non-local writes (except the
// supported 32-bit general store) and absolute or indexed frame reads. Fail
// closed instead of letting the emitter skip a form or reference an undeclared
// host local.
//
// collect_emitter_support_failures performs exactly the same per-instruction
// checks/order/reason text as the old validate_emitter_support loop, one
// failure per rejected instruction (the single predicate stays here).
std::vector<EmitterSupportFailure> collect_emitter_support_failures(
    guest_ea function_ea, const FunctionAnalysis& analysis) {
    std::vector<EmitterSupportFailure> failures;
    std::vector<guest_ea> consumed_push_eas;
    for (const CallSiteFact& site : analysis.facts.call_sites) {
        for (const CallArgFact& arg : site.args) {
            consumed_push_eas.push_back(arg.source_ea);
        }
    }
    auto reject = [&](const ValidatedInsn& validated,
                      EmitterSupportFailureKind kind, const char* form,
                      std::string reason) {
        std::optional<std::string> mnemonic;
        if (!validated.insn.mnemonic.empty()) {
            mnemonic = validated.insn.mnemonic;
        }
        EmitterSupportFailure failure;
        failure.kind = kind;
        failure.insn_ea = validated.insn.ea;
        failure.mnemonic = mnemonic;
        failure.diagnostic =
            make_diag(kFormUnsupported, form, std::move(reason), function_ea,
                      validated.insn.ea, mnemonic);
        failures.push_back(std::move(failure));
    };
    for (const ValidatedInsn& validated : analysis.insns) {
        const InsnEffects& eff = validated;
        if (eff.role == InsnRole::Structural &&
            eff.structure == StructuralKind::None) {
            // Direct calls carry StructuralKind::CallDirect; any is_call form
            // reaching this branch is a register/memory indirect call. The
            // diagnostic form/reason stay identical to the old first failure;
            // only the additive classification splits IndirectCall for P6's
            // owner/target-slice mapping (L-5/L-7).
            reject(validated,
                   eff.is_call
                       ? EmitterSupportFailureKind::IndirectCall
                       : EmitterSupportFailureKind::StructuralForm,
                   "function_structure",
                   "structural instruction form is not emitted by the "
                   "current emitter");
            continue;
        }
        if (eff.is_lea) {
            reject(validated, EmitterSupportFailureKind::Lea, "function_emit",
                   "LEA is not emitted by the current emitter");
            continue;
        }
        if (eff.is_fs0) {
            reject(validated, EmitterSupportFailureKind::Fs0, "function_emit",
                   "fs:[0] is not emitted by the current emitter");
            continue;
        }
        if (eff.is_16bit_test) {
            reject(validated, EmitterSupportFailureKind::Test16,
                   "function_emit",
                   "16-bit test is outside the current emitter's "
                   "32-bit flag model");
            continue;
        }
        if (eff.is_xor_ebp) {
            reject(validated, EmitterSupportFailureKind::FrameRegisterReference,
                   "function_emit",
                   "xor r32,ebp references guest EBP, which has no "
                   "declared host local");
            continue;
        }
        if (eff.is_mov_reg_esp) {
            reject(validated, EmitterSupportFailureKind::FrameRegisterReference,
                   "function_emit",
                   "mov r32,esp references guest ESP, which has no "
                   "declared host local");
            continue;
        }
        if (eff.is_mov_mem_ebp_esp) {
            reject(validated, EmitterSupportFailureKind::FrameRegisterReference,
                   "function_emit",
                   "mov [mem],esp references guest ESP, which has no "
                   "declared host local");
            continue;
        }
        if (eff.is_push && eff.structure == StructuralKind::PushCallArg) {
            bool consumed = false;
            for (guest_ea ea : consumed_push_eas) {
                if (ea == validated.insn.ea) {
                    consumed = true;
                    break;
                }
            }
            if (!consumed) {
                reject(validated, EmitterSupportFailureKind::UnclaimedBodyPush,
                       "function_structure",
                       "body push is not part of an adjacent direct-call "
                       "argument cluster and would be silently dropped");
                continue;
            }
        }
        if (eff.mem.has_value()) {
            const ValidatedMemAccess& mem = *eff.mem;
            if (mem.read && mem.write) {
                reject(validated,
                       EmitterSupportFailureKind::MemoryReadModifyWrite,
                       "function_emit",
                       "read-modify-write memory is not emitted by the "
                       "current emitter");
                continue;
            }
            if (mem.write &&
                mem.kind != ValidatedMemKind::StackLocal) {
                // The only supported non-local store is the 32-bit general
                // mov dword [base+disp], r32/imm32 with a non-frame GPR base
                // and no index. The operand-shape predicates are shared with
                // CfgEmitter::emit_mov; everything else stays fail-closed.
                const bool supported_general_write =
                    mem.kind == ValidatedMemKind::General && !mem.read &&
                    mem.width_bits == 32 &&
                    validated.insn.op == Op::Mov &&
                    validated.insn.operand_count == 2 &&
                    validated.insn.operands[0].kind == OperandKind::Mem &&
                    v2_memory_write_operand(validated.insn.operands[0]) &&
                    v2_memory_write_source_operand(
                        validated.insn.operands[1]);
                if (!supported_general_write) {
                    reject(validated,
                           EmitterSupportFailureKind::NonLocalMemoryWrite,
                           "function_emit",
                           "non-local memory write is not emitted by "
                           "the current emitter");
                    continue;
                }
            }
            if (!mem.write &&
                (mem.kind == ValidatedMemKind::Absolute ||
                 mem.kind == ValidatedMemKind::FrameIndexed ||
                 mem.kind == ValidatedMemKind::FrameOther)) {
                reject(validated,
                       EmitterSupportFailureKind::AbsoluteOrFrameMemoryRead,
                       "function_emit",
                       "absolute/frame-indexed/frame-other memory read "
                       "is not emitted by the current emitter");
                continue;
            }
        }
    }
    return failures;
}

bool validate_emitter_support(guest_ea function_ea,
                              const FunctionAnalysis& analysis,
                              Diagnostic* diagnostic) {
    const std::vector<EmitterSupportFailure> failures =
        collect_emitter_support_failures(function_ea, analysis);
    if (failures.empty()) {
        return true;
    }
    return fail(diagnostic, failures.front().diagnostic);
}

// Call-plan completeness over analysis.facts.call_sites (the only canonical
// input). The target ABI/params/stack_off/hole/surplus checks are the
// resolver's responsibility and are not repeated here.
bool validate_call_plans(guest_ea function_ea,
                         const FunctionAnalysis& analysis,
                         std::span<const CallEmitPlan> calls,
                         Diagnostic* diagnostic) {
    const std::vector<CallSiteFact>& sites = analysis.facts.call_sites;
    std::vector<const CallEmitPlan*> plans;
    plans.reserve(calls.size());
    for (const CallEmitPlan& plan : calls) {
        plans.push_back(&plan);
    }
    // Deterministic order: stable sort by call_ea; duplicates are adjacent.
    std::stable_sort(plans.begin(), plans.end(),
                     [](const CallEmitPlan* a, const CallEmitPlan* b) {
                         return a->call_ea < b->call_ea;
                     });
    for (std::size_t i = 1; i < plans.size(); ++i) {
        if (plans[i]->call_ea == plans[i - 1]->call_ea) {
            return fail(
                diagnostic,
                make_diag("gen.call_plan_mismatch", "function_call_plan",
                          "duplicate CallEmitPlan for call EA " +
                              detail::format_ea(plans[i]->call_ea),
                          function_ea, plans[i]->call_ea,
                          std::string("call")));
        }
    }
    auto has_site = [&sites](guest_ea ea) {
        for (const CallSiteFact& site : sites) {
            if (site.ea == ea) {
                return true;
            }
        }
        return false;
    };
    for (const CallEmitPlan* plan : plans) {
        if (!has_site(plan->call_ea)) {
            return fail(
                diagnostic,
                make_diag("gen.call_plan_mismatch", "function_call_plan",
                          "CallEmitPlan for " +
                              detail::format_ea(plan->call_ea) +
                              " has no matching call site",
                          function_ea, plan->call_ea,
                          std::string("call")));
        }
    }
    // Function-wide candidate pushes: every recorded call site contributes its
    // analyzer-observed candidate push cluster. The resolver may attribute a
    // push to a later call (deferred early push), so provenance is global, not
    // per-site; each candidate push may still be consumed by at most one plan
    // argument across all plans.
    std::vector<const CallArgFact*> candidates;
    for (const CallSiteFact& site : sites) {
        for (const CallArgFact& arg : site.args) {
            candidates.push_back(&arg);
        }
    }
    std::vector<guest_ea> used_push_eas;
    for (const CallSiteFact& site : sites) {
        const CallEmitPlan* match = nullptr;
        for (const CallEmitPlan* plan : plans) {
            if (plan->call_ea == site.ea) {
                match = plan;
                break;
            }
        }
        if (match == nullptr) {
            return fail(
                diagnostic,
                make_diag("gen.call_plan_missing", "function_call_plan",
                          "call site " + detail::format_ea(site.ea) +
                              " has no matching CallEmitPlan",
                          function_ea, site.ea, std::string("call")));
        }
        // Each non-Reg plan argument must come from a recorded candidate push
        // (order/filtering and deferred attribution are the resolver's
        // responsibility; provenance is the function's). Kind::Reg (F2a) is a
        // call-point register source, never a push source; fail closed unless
        // it is the single ECX source at args[0] with push_ea 0.
        std::size_t reg_arg_count = 0;
        for (std::size_t arg_index = 0; arg_index < match->args.size();
             ++arg_index) {
            const CallArgSource& plan_arg = match->args[arg_index];
            if (plan_arg.kind == CallArgSource::Kind::Reg) {
                ++reg_arg_count;
                if (arg_index != 0 || reg_arg_count > 1) {
                    return fail(
                        diagnostic,
                        make_diag("gen.call_plan_mismatch",
                                  "function_call_plan",
                                  "CallEmitPlan for call site " +
                                      detail::format_ea(site.ea) +
                                      " has a register source outside args[0] "
                                      "or more than one register source",
                                  function_ea, site.ea, std::string("call")));
                }
                if (plan_arg.push_ea != 0) {
                    return fail(
                        diagnostic,
                        make_diag("gen.call_plan_mismatch",
                                  "function_call_plan",
                                  "CallEmitPlan register source for call site " +
                                      detail::format_ea(site.ea) +
                                      " has a non-zero push EA",
                                  function_ea, site.ea, std::string("call")));
                }
                const u8 reg_index = static_cast<u8>(plan_arg.gpr);
                if (reg_index != static_cast<u8>(Gpr32::Ecx)) {
                    return fail(
                        diagnostic,
                        make_diag("gen.call_plan_mismatch",
                                  "function_call_plan",
                                  "CallEmitPlan register source for call site " +
                                      detail::format_ea(site.ea) +
                                      " is not ECX; F2a register sources are "
                                      "only ECX",
                                  function_ea, site.ea, std::string("call")));
                }
                continue;
            }
            if (std::find(used_push_eas.begin(), used_push_eas.end(),
                          plan_arg.push_ea) != used_push_eas.end()) {
                return fail(
                    diagnostic,
                    make_diag("gen.call_plan_mismatch", "function_call_plan",
                              "CallEmitPlan argument for call site " +
                                  detail::format_ea(site.ea) +
                                  " reuses candidate push EA " +
                                  detail::format_ea(plan_arg.push_ea) +
                                  " already attributed to another plan "
                                  "argument",
                              function_ea, site.ea, std::string("call")));
            }
            bool found = false;
            for (const CallArgFact* candidate : candidates) {
                if (same_arg(plan_arg, *candidate)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return fail(
                    diagnostic,
                    make_diag("gen.call_plan_mismatch", "function_call_plan",
                              "CallEmitPlan argument for call site " +
                                  detail::format_ea(site.ea) +
                                  " does not match a candidate push "
                                  "argument (push EA " +
                                  detail::format_ea(plan_arg.push_ea) + ")",
                              function_ea, site.ea, std::string("call")));
            }
            used_push_eas.push_back(plan_arg.push_ea);
        }
    }
    return true;
}

// FramePlan fail-closed check. Required-ness is derived from canonical analysis
// facts (never from plan presence); a required plan must exist, match the
// entry identity and cover the required materialized slots/ranges. An extra
// plan for a function whose facts do not require one is not passed to the
// emitter.
bool validate_frame_plan(guest_ea function_ea,
                         const FunctionAnalysis& analysis,
                         const threads::FramePlan* frame_plan,
                         Diagnostic* diagnostic) {
    guest_ea first_site = 0;
    if (!frame_plan_required(analysis, &first_site)) {
        return true;
    }
    const std::optional<guest_ea> site_ea =
        first_site != 0 ? std::optional<guest_ea>(first_site) : std::nullopt;
    if (frame_plan == nullptr) {
        return fail(
            diagnostic,
            make_diag("gen.frame_plan_missing", "function_frame_plan",
                      "analysis requires a FramePlan for frame access/LEA/"
                      "indexed/address formation, but GenerateInputs."
                      "frame_plan is null",
                      function_ea, site_ea, std::nullopt));
    }
    if (frame_plan->function_ea != function_ea) {
        return fail(
            diagnostic,
            make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                      "FramePlan.function_ea " +
                          detail::format_ea(frame_plan->function_ea) +
                          " does not match entry.ea " +
                          detail::format_ea(function_ea),
                      function_ea, std::nullopt, std::nullopt));
    }
    for (const FrameAccessFact& access : analysis.facts.frame_accesses) {
        if (!frame_access_requires_plan(access)) {
            continue;
        }
        const std::optional<guest_ea> at =
            access.source_ea != 0
                ? std::optional<guest_ea>(access.source_ea)
                : std::nullopt;
        if (access.fail_closed || access.dynamic_address ||
            access.resolution == FrameAccessResolution::DynamicUnresolved ||
            access.kind == FrameAccessKind::EspRelative) {
            return fail(
                diagnostic,
                make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                          "frame access at " +
                              detail::format_ea(access.source_ea) +
                              " is fail-closed/dynamic and cannot be covered "
                              "by a FramePlan",
                          function_ea, at, std::nullopt));
        }
        if (access.resolution == FrameAccessResolution::ProvenEnvelope) {
            if (!access.has_envelope || access.envelope_span_bytes == 0) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "indexed frame access at " +
                                  detail::format_ea(access.source_ea) +
                                  " has no proven envelope",
                              function_ea, at, std::nullopt));
            }
            const std::int64_t lo = access.envelope_low_disp;
            const std::int64_t hi =
                lo + static_cast<std::int64_t>(access.envelope_span_bytes);
            if (!materialized_slots_cover_range(*frame_plan, lo, hi)) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "FramePlan materialized slots do not cover the "
                              "frame envelope of access at " +
                                  detail::format_ea(access.source_ea),
                              function_ea, at, std::nullopt));
            }
            continue;
        }
        if (access.has_index) {
            return fail(
                diagnostic,
                make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                          "indexed frame access at " +
                              detail::format_ea(access.source_ea) +
                              " is not a proven envelope",
                          function_ea, at, std::nullopt));
        }
        if (access.kind == FrameAccessKind::AddressFormed) {
            if (!materialized_slot_covers_point(*frame_plan, access.disp,
                                                false)) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "FramePlan has no materialized slot covering the "
                              "address-formed frame location of access at " +
                                  detail::format_ea(access.source_ea),
                              function_ea, at, std::nullopt));
            }
            continue;
        }
        if (access.kind == FrameAccessKind::EspCapture) {
            if (!materialized_slot_covers_point(*frame_plan, access.disp,
                                                true)) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "FramePlan has no materialized EspCapture slot "
                              "covering the ESP capture at " +
                                  detail::format_ea(access.source_ea),
                              function_ea, at, std::nullopt));
            }
            continue;
        }
        // Fixed Read/Write/ReadModifyWrite accesses to host locals / stack
        // args need no FramePlan materialization.
    }
    return true;
}

bool validate_eh_emit_plan(guest_ea function_ea,
                           const FunctionAnalysis& analysis,
                           const eh::EhEmitPlan* plan,
                           Diagnostic* diagnostic) {
    if (!eh_plan_required(analysis)) {
        return true;
    }
    if (plan == nullptr) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_missing", "function_eh_emit_plan",
                      "analysis requires an EhEmitPlan for EH/GS/node/FS "
                      "shape, but GenerateInputs.eh_emit_plan is null",
                      function_ea, std::nullopt, std::nullopt));
    }
    if (!plan->complete) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                      "EhEmitPlan.complete is false",
                      function_ea, std::nullopt, std::nullopt));
    }
    if (!plan->entry_bound) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                      "EhEmitPlan.entry_bound is false",
                      function_ea, std::nullopt, std::nullopt));
    }
    if (plan->function_entry_ea != function_ea) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                      "EhEmitPlan.function_entry_ea " +
                          detail::format_ea(plan->function_entry_ea) +
                          " does not match entry.ea " +
                          detail::format_ea(function_ea),
                      function_ea, std::nullopt, std::nullopt));
    }
    for (const eh::EhEmitSite& site : plan->sites) {
        if (site.ea == 0 || !analysis_has_insn(analysis, site.ea)) {
            const std::optional<guest_ea> at =
                site.ea != 0 ? std::optional<guest_ea>(site.ea) : std::nullopt;
            return fail(
                diagnostic,
                make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                          "EhEmitPlan site " +
                              detail::format_ea(site.ea) +
                              " is not an instruction of the analyzed function",
                          function_ea, at, std::nullopt));
        }
    }
    // Canonical EH prologue facts must be represented by matching plan sites.
    const EhFramePrologueFacts& prologue =
        analysis.facts.eh_region.prologue;
    struct ExpectedSite {
        guest_ea ea;
        eh::EhEmitSiteKind kind;
        const char* name;
    };
    const ExpectedSite expected[] = {
        {prologue.push_minus_one_ea,
         eh::EhEmitSiteKind::ProloguePushMinusOne, "push -1"},
        {prologue.push_handler_ea, eh::EhEmitSiteKind::ProloguePushHandler,
         "push handler"},
        {prologue.fs0_read_ea, eh::EhEmitSiteKind::PrologueFs0Read,
         "fs:[0] read"},
        {prologue.fs0_push_ea,
         eh::EhEmitSiteKind::ProloguePushSavedFsChain,
         "saved fs-chain push"},
        {prologue.node_lea_ea, eh::EhEmitSiteKind::PrologueNodeLea,
         "EH node LEA"},
        {prologue.fs0_write_ea, eh::EhEmitSiteKind::PrologueFs0Write,
         "fs:[0] write"},
        {prologue.esp_capture_ea, eh::EhEmitSiteKind::PrologueEspCapture,
         "ESP capture"},
    };
    for (const ExpectedSite& expect : expected) {
        if (expect.ea == 0) {
            continue;
        }
        bool found = false;
        for (const eh::EhEmitSite& site : plan->sites) {
            if (site.ea == expect.ea && site.kind == expect.kind) {
                found = true;
                break;
            }
        }
        if (!found) {
            return fail(
                diagnostic,
                make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                          std::string("EhEmitPlan has no matching ") +
                              expect.name + " site for the canonical EH "
                              "prologue at " +
                              detail::format_ea(expect.ea),
                          function_ea, std::optional<guest_ea>(expect.ea),
                          std::nullopt));
        }
    }
    return true;
}

// Map a shared validation failure to the generic generation-entry diagnostic.
// Non-whole failures keep R2 make_generation_validation_diagnostic's code and
// forms (flags_undefined/local_undefined/gpr_undefined/gpr_after_restore/
// return_defs); whole-function failures are mapped here so the existing
// gen.undef_value_use / gen.abi_missing / gen.layout_mismatch semantics are
// preserved instead of the generic WholeFunction fallback.
bool map_validation_failure(guest_ea function_ea,
                            const FunctionAnalysis& analysis,
                            const GenerationValidationFailure& failure,
                            Diagnostic* diagnostic) {
    if (failure.kind == GenerationValidationFailureKind::WholeFunction) {
        const WholeFunctionViolation& violation = failure.whole;
        switch (violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(
                    diagnostic,
                    make_diag(kDiagCodeUndefValueUse,
                              "function_entry_live_in",
                              "caller has a GPR read before write; the entry "
                              "live-in is not allowed by the supplied "
                              "validation constraints",
                              function_ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
            case WholeFunctionViolationKind::kExitWritesRequireEax:
                return fail(
                    diagnostic,
                    make_diag(
                        kDiagCodeAbiMissing, "function_abi_writes",
                        "caller requires GuestAbi.writes to equal the analyzed "
                        "exit_writes and to contain EAX; abi.writes mask=" +
                            detail::format_u32_literal(
                                violation.expected.mask()) +
                            " facts.exit_writes mask=" +
                            detail::format_u32_literal(violation.actual.mask()),
                        function_ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(
                    diagnostic,
                    make_diag(kDiagCodeLayoutMismatch, "function_stack_arg",
                              "caller stack-argument read [ebp+" +
                                  std::to_string(violation.stack_arg_disp) +
                                  "] does not map to a declared caller ABI "
                                  "stack parameter",
                              function_ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diag(kDiagCodeAbiMissing, "function_abi",
                                      "caller whole-function check failed",
                                      function_ea, std::nullopt,
                                      std::nullopt));
        }
    }
    Diagnostic mapped =
        make_generation_validation_diagnostic(analysis, failure);
    return fail(diagnostic, std::move(mapped));
}

}  // namespace age::engine::codegen
