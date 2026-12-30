// age-engine ABI-only liveness/RD guard.
//
// Synthetic byte streams only (no corpus asset). Each case analyzes a small
// function with the unified analyzer and asserts the GPR backward-liveness,
// EBP argument-slot reaching-definitions, and stack-slot shape behavior. The
// current ABI policy treats writes to [ebp+8+4k] as parameter assignment,
// includes written-before-read reads as parameters, keeps ret imm authoritative
// for cleanup (conflicts fail, holes are not filled), and carries
// stack_slot_analysis_unknown as a diagnostic marker rather than a gate. The
// expected values are properties of these synthetic inputs, not counts of the
// real AGE closure.

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "analysis/abi_facts.h"
#include "analysis/analysis_projection.h"
#include "analysis/validator.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::codegen;

constexpr guest_ea kFunctionEa = 0x00401000u;

int g_failures = 0;

void check(bool condition, const std::string& label, const char* detail = "") {
    if (condition) {
        return;
    }
    ++g_failures;
    std::printf("FAIL %s%s%s\n", label.c_str(), detail[0] ? ": " : "", detail);
}

std::vector<u8> bytes_of(std::initializer_list<unsigned> values) {
    std::vector<u8> out;
    for (unsigned value : values) {
        out.push_back(static_cast<u8>(value));
    }
    return out;
}

bool analyze(const std::vector<u8>& bytes, FunctionAnalysis* analysis,
             Diagnostic* diagnostic) {
    return analyze_function(std::span<const u8>(bytes.data(), bytes.size()),
                            kFunctionEa, analysis, diagnostic);
}

const InsnLivenessFact* liveness_at(const FunctionAnalysis& analysis,
                                    guest_ea ea) {
    for (const InsnLivenessFact& fact : analysis.facts.insn_liveness) {
        if (fact.ea == ea) {
            return &fact;
        }
    }
    return nullptr;
}

const StackSlotUseFact* use_at(const FunctionAnalysis& analysis,
                               guest_ea read_ea) {
    for (const StackSlotUseFact& use : analysis.facts.stack_slot_uses) {
        if (use.read_ea == read_ea) {
            return &use;
        }
    }
    return nullptr;
}

bool reaching_has(const StackSlotUseFact& use, SlotDefinitionSource source,
                  guest_ea ea) {
    for (const SlotDefinitionFact& def : use.reaching) {
        if (def.source == source && def.ea == ea) {
            return true;
        }
    }
    return false;
}

bool infer_auto(const AbiFacts& facts, GuestAbi* abi, Diagnostic* diagnostic) {
    return infer_generic_abi_from_facts(facts, kFunctionEa,
                                        EcxRolePolicy::AutoFromFacts,
                                        EcxRole::NotAParameter, abi, diagnostic);
}

// Guard A: `call` defines EAX/ECX/EDX/flags; per-instruction live_out shows
// whether the call result is actually consumed.
void guard_a_call_eax_live_out() {
    Diagnostic diagnostic;
    FunctionAnalysis consumed;
    const std::vector<u8> a = bytes_of({0x55, 0x89, 0xE5, 0xE8, 0x00, 0x10,
                                        0x00, 0x00, 0x83, 0xC0, 0x01, 0x5D,
                                        0xC3});
    check(analyze(a, &consumed, &diagnostic), "guard A (call;add eax) analyzes");
    const InsnLivenessFact* call =
        liveness_at(consumed, 0x00401003u);
    check(call != nullptr, "guard A call liveness fact exists");
    if (call != nullptr) {
        check(call->gpr_live_out[static_cast<std::size_t>(Gpr32::Eax)] ==
                  0x0F,
              "guard A call live_out EAX == 0x0F");
    }
    check(consumed.facts.entry_live_in.mask() == 0,
          "guard A entry_live_in empty");
    {
        AbiFacts facts = abi_facts_from_analysis(consumed);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "guard A consumed ABI inference succeeds");
        check(abi.params_count == 0 && abi.params.empty(),
              "guard A consumed params_count == 0");
    }

    FunctionAnalysis overwritten;
    const std::vector<u8> b = bytes_of({0x55, 0x89, 0xE5, 0xE8, 0x00, 0x10,
                                        0x00, 0x00, 0xB8, 0x00, 0x00, 0x00,
                                        0x00, 0x5D, 0xC3});
    check(analyze(b, &overwritten, &diagnostic),
          "guard A (call;mov eax,0) analyzes");
    const InsnLivenessFact* call_b = liveness_at(overwritten, 0x00401003u);
    check(call_b != nullptr, "guard A (B) call liveness fact exists");
    if (call_b != nullptr) {
        check(call_b->gpr_live_out[static_cast<std::size_t>(Gpr32::Eax)] == 0,
              "guard A (B) call live_out EAX == 0");
    }
    check(overwritten.facts.entry_live_in.mask() == 0,
          "guard A (B) entry_live_in empty");
    {
        AbiFacts facts = abi_facts_from_analysis(overwritten);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "guard A (B) ABI inference succeeds");
        check(abi.params_count == 0 && abi.params.empty(),
              "guard A (B) params_count == 0");
    }
}

// Guard B: argument address taken by `lea [ebp+8]`, passed to a call, then
// read. The read's reaching contains the call's CallMayWrite; the control
// function without lea/call stays read-before-write with only CallerEntry.
void guard_b_call_may_write() {
    Diagnostic diagnostic;
    FunctionAnalysis positive;
    const std::vector<u8> b =
        bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x4D, 0x08, 0x51, 0xE8, 0x00,
                  0x10, 0x00, 0x00, 0x83, 0xC4, 0x04, 0x8B, 0x45, 0x08,
                  0x5D, 0xC3});
    check(analyze(b, &positive, &diagnostic),
          "guard B (lea;push;call;read) analyzes");
    const StackSlotUseFact* read =
        use_at(positive, 0x0040100Fu);
    check(read != nullptr, "guard B read use fact exists");
    if (read != nullptr) {
        check(reaching_has(*read, SlotDefinitionSource::CallerEntry, 0),
              "guard B read reaching has CallerEntry");
        check(reaching_has(*read, SlotDefinitionSource::CallMayWrite,
                           0x00401007u),
              "guard B read reaching has CallMayWrite(call)");
        check(!read->unknown, "guard B read itself is not Unknown");
        check(read->ebp_disp == 8 && read->width_bits == 32,
              "guard B read is slot 8 / width 32");
    }
    check(positive.facts.stack_slot_analysis_unknown,
          "guard B function stack_slot_analysis_unknown true (lea)");
    check(positive.facts.stack_arg_reads.size() == 1 &&
              positive.facts.stack_arg_reads[0].ebp_disp == 8 &&
              positive.facts.stack_arg_reads[0].written_before_read,
          "guard B StackArgRead slot 8 written_before_read true");
    {
        AbiFacts facts = abi_facts_from_analysis(positive);
        check(facts.stack_slot_analysis_unknown,
              "guard B projected stack_slot_analysis_unknown true");
        check(facts.stack_arg_reads.size() == 1 &&
                  facts.stack_arg_reads[0].written_before_read,
              "guard B projected StackArgRead keeps written_before_read true");
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "guard B positive ABI inference succeeds");
        check(abi.params_count == 1 && abi.params.size() == 1,
              "guard B positive params_count == 1 (WBR read is a parameter)");
        if (abi.params.size() == 1) {
            check(abi.params[0].loc.kind == Location::Kind::Stack &&
                      abi.params[0].loc.stack_off == 0 &&
                      abi.params[0].cls == AbiClass::I32 &&
                      abi.params[0].size == 4 && !abi.params[0].is_this,
                  "guard B positive params[0] is stack arg0 [ebp+8]");
        }
    }

    FunctionAnalysis control;
    const std::vector<u8> c =
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
    check(analyze(c, &control, &diagnostic), "guard B control analyzes");
    const StackSlotUseFact* control_read =
        use_at(control, 0x00401003u);
    check(control_read != nullptr, "guard B control read use fact exists");
    if (control_read != nullptr) {
        check(reaching_has(*control_read,
                           SlotDefinitionSource::CallerEntry, 0),
              "guard B control reaching has CallerEntry");
        check(control_read->reaching.size() == 1,
              "guard B control reaching has only CallerEntry");
        check(!control_read->unknown, "guard B control read not Unknown");
    }
    check(!control.facts.stack_slot_analysis_unknown,
          "guard B control stack_slot_analysis_unknown false");
    check(control.facts.stack_arg_reads.size() == 1 &&
              !control.facts.stack_arg_reads[0].written_before_read,
          "guard B control StackArgRead written_before_read false");
    AbiFacts control_facts = abi_facts_from_analysis(control);
    GuestAbi control_abi;
    Diagnostic control_diag;
    check(infer_auto(control_facts, &control_abi, &control_diag),
          "guard B control ABI inference succeeds");
    check(control_abi.params_count == 1 && control_abi.params.size() == 1,
          "guard B control params_count == 1");
    if (control_abi.params.size() == 1) {
        check(control_abi.params[0].loc.kind == Location::Kind::Stack &&
                  control_abi.params[0].loc.stack_off == 0,
              "guard B control params[0] is stack arg0 [ebp+8]");
    }
}

// Guard C: loop head read; the back edge makes the head read see both the
// entry CallerEntry and the in-loop ExplicitWrite.
void guard_c_loop_reaching() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> c =
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x83, 0xC0, 0x01,
                  0x89, 0x45, 0x08, 0x83, 0xF8, 0x0A, 0x7C, 0xF2, 0x5D,
                  0xC3});
    check(analyze(c, &analysis, &diagnostic), "guard C loop analyzes");
    const StackSlotUseFact* read = use_at(analysis, 0x00401003u);
    check(read != nullptr, "guard C head read use fact exists");
    if (read != nullptr) {
        check(reaching_has(*read, SlotDefinitionSource::CallerEntry, 0),
              "guard C head read reaching has CallerEntry");
        check(reaching_has(*read, SlotDefinitionSource::ExplicitWrite,
                           0x00401009u),
              "guard C head read reaching has ExplicitWrite(loop write)");
        check(!read->unknown, "guard C head read reaching not Unknown");
    }
    check(analysis.facts.stack_arg_reads.size() == 1 &&
              analysis.facts.stack_arg_reads[0].written_before_read,
          "guard C StackArgRead written_before_read true");
    check(!analysis.facts.stack_slot_analysis_unknown,
          "guard C stack_slot_analysis_unknown false");
    {
        AbiFacts facts = abi_facts_from_analysis(analysis);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "guard C ABI inference succeeds (loop WBR read kept)");
        check(abi.params_count == 1 && abi.params.size() == 1,
              "guard C params_count == 1");
        if (abi.params.size() == 1) {
            check(abi.params[0].loc.kind == Location::Kind::Stack &&
                      abi.params[0].loc.stack_off == 0,
                  "guard C params[0] is stack arg0 [ebp+8]");
        }
    }
}

// D3: `call dword ptr [ebp+8]` target-memory read is a StackArg read and is
// evaluated before this call's own CallMayWrite.
void guard_d3_call_target_mem_read() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> d =
        bytes_of({0x55, 0x89, 0xE5, 0xFF, 0x55, 0x08, 0x5D, 0xC3});
    check(analyze(d, &analysis, &diagnostic), "D3 call [ebp+8] analyzes");
    check(analysis.facts.stack_arg_reads.size() == 1,
          "D3 stack_arg_reads has one entry");
    if (analysis.facts.stack_arg_reads.size() == 1) {
        const StackArgRead& read = analysis.facts.stack_arg_reads[0];
        check(read.ebp_relative && read.ebp_disp == 8 &&
                  read.width_bits == 32 && !read.byval_copy &&
                  !read.object_field,
              "D3 StackArgRead disp 8 width 32");
    }
    check(analysis.facts.stack_slot_uses.size() == 1,
          "D3 stack_slot_uses has one entry");
    const StackSlotUseFact* use = use_at(analysis, 0x00401003u);
    check(use != nullptr, "D3 use read_ea is the call EA");
    if (use != nullptr) {
        check(use->ebp_disp == 8 && use->width_bits == 32,
              "D3 use slot 8 width 32");
        check(reaching_has(*use, SlotDefinitionSource::CallerEntry, 0),
              "D3 reaching has CallerEntry");
        check(!reaching_has(*use, SlotDefinitionSource::CallMayWrite,
                            0x00401003u),
              "D3 reaching does not contain this call's CallMayWrite");
        check(!use->unknown, "D3 use is not Unknown");
    }
    check(!analysis.facts.stack_slot_analysis_unknown,
          "D3 stack_slot_analysis_unknown false");
    {
        AbiFacts facts = abi_facts_from_analysis(analysis);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "D3 ABI inference succeeds");
        check(abi.params_count == 1 && abi.params.size() == 1,
              "D3 params_count == 1");
        if (abi.params.size() == 1) {
            check(abi.params[0].loc.kind == Location::Kind::Stack &&
                      abi.params[0].loc.stack_off == 0,
                  "D3 params[0] is stack arg0 [ebp+8]");
        }
    }
}

// D2-only: the only unknown trigger is the forward EBP LEA. The plain read is
// read-before-write, so under the current policy the unknown marker is carried
// but does not fail the ABI; the read must still become a parameter.
void guard_d2_unknown_policy() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> d =
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8D, 0x4D, 0x08,
                  0x5D, 0xC3});
    check(analyze(d, &analysis, &diagnostic), "D2-only analyzes");
    check(analysis.facts.stack_slot_analysis_unknown,
          "D2-only stack_slot_analysis_unknown true");
    check(analysis.facts.stack_arg_reads.size() == 1 &&
              !analysis.facts.stack_arg_reads[0].written_before_read,
          "D2-only StackArgRead written_before_read false");
    AbiFacts facts = abi_facts_from_analysis(analysis);
    check(facts.stack_slot_analysis_unknown,
          "D2-only projected stack_slot_analysis_unknown true");
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    check(infer_auto(facts, &abi, &abi_diagnostic),
          "D2-only ABI inference succeeds with unknown marker");
    check(abi.params_count == 1 && abi.params.size() == 1,
          "D2-only params_count == 1");
    if (abi.params.size() == 1) {
        check(abi.params[0].loc.kind == Location::Kind::Stack &&
                  abi.params[0].loc.stack_off == 0 &&
                  abi.params[0].cls == AbiClass::I32 &&
                  abi.params[0].size == 4 && !abi.params[0].is_this,
              "D2-only params[0] is stack arg0 [ebp+8]");
    }

    FunctionAnalysis control;
    const std::vector<u8> c =
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
    check(analyze(c, &control, &diagnostic), "D2-only control analyzes");
    check(!control.facts.stack_slot_analysis_unknown,
          "D2-only control stack_slot_analysis_unknown false");
    AbiFacts control_facts = abi_facts_from_analysis(control);
    GuestAbi control_abi;
    Diagnostic control_diag;
    check(infer_auto(control_facts, &control_abi, &control_diag),
          "D2-only control ABI inference succeeds");
    check(control_abi.params_count == 1 &&
              control_abi.params.size() == 1,
          "D2-only control params_count == 1");
    if (control_abi.params.size() == 1) {
        check(control_abi.params[0].loc.kind == Location::Kind::Stack &&
                  control_abi.params[0].loc.stack_off == 0,
              "D2-only control params[0] is stack arg0 [ebp+8]");
    }
}

// Call defines ECX/EDX (not only EAX): reads of ECX/EDX after the call must not
// leak into entry_live_in.
void guard_call_defines_ecx_edx() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> c =
        bytes_of({0x55, 0x89, 0xE5, 0xE8, 0x00, 0x10, 0x00, 0x00, 0x8B,
                  0xC1, 0x03, 0xC2, 0x5D, 0xC3});
    check(analyze(c, &analysis, &diagnostic), "call ECX/EDX analyzes");
    check(analysis.facts.entry_live_in.mask() == 0,
          "call ECX/EDX entry_live_in empty");
    {
        AbiFacts facts = abi_facts_from_analysis(analysis);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "call ECX/EDX ABI inference succeeds");
        check(abi.params_count == 0 && abi.params.empty(),
              "call ECX/EDX params_count == 0");
    }
}

// Frameless no-stack leaf: RD/liveness still run and the unknown default must
// be cleared to false; generic ABI inference succeeds.
void guard_frameless_no_stack() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> c = bytes_of({0x8B, 0xC1, 0xC3});
    check(analyze(c, &analysis, &diagnostic), "frameless no-stack analyzes");
    check(!analysis.facts.stack_slot_analysis_unknown,
          "frameless no-stack stack_slot_analysis_unknown false");
    check(analysis.facts.stack_slot_uses.empty(),
          "frameless no-stack has no stack slot uses");
    check(analysis.facts.entry_live_in ==
              RegSet::of(age::engine::abi::Reg::ECX),
          "frameless no-stack entry_live_in == {ECX}");
    AbiFacts facts = abi_facts_from_analysis(analysis);
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    check(infer_auto(facts, &abi, &abi_diagnostic),
          "frameless no-stack ABI inference succeeds");
    check(abi.params_count == 1 && abi.params.size() == 1,
          "frameless no-stack params_count == 1 (ECX this)");
    if (abi.params.size() == 1) {
        check(abi.params[0].loc.kind == Location::Kind::Reg &&
                  abi.params[0].loc.reg == age::engine::abi::Reg::ECX &&
                  abi.params[0].is_this && abi.params[0].cls == AbiClass::I32 &&
                  abi.params[0].size == 4,
              "frameless no-stack params[0] is this_arg in ECX");
    }
}

// Save-push: the callee-saved save push read is not a value use.
void guard_save_push() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> c =
        bytes_of({0x55, 0x89, 0xE5, 0x53, 0xB8, 0x00, 0x00, 0x00, 0x00,
                  0x5B, 0x5D, 0xC3});
    check(analyze(c, &analysis, &diagnostic), "save-push analyzes");
    check(analysis.facts.entry_live_in.mask() == 0,
          "save-push entry_live_in empty (save read excluded)");
    {
        AbiFacts facts = abi_facts_from_analysis(analysis);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        check(infer_auto(facts, &abi, &abi_diagnostic),
              "save-push ABI inference succeeds");
        check(abi.params_count == 0 && abi.params.empty(),
              "save-push params_count == 0");
    }
}

// WBR-without-LEA: the only WBR provenance is an opaque call's may-write.
// The read must still become the stack parameter (deleting the gate alone is
// not enough; the infer_guest_abi skip must be gone too).
void guard_wbr_without_lea() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> b =
        bytes_of({0x55, 0x89, 0xE5, 0xE8, 0x00, 0x10, 0x00, 0x00, 0x83,
                  0xC4, 0x04, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
    check(analyze(b, &analysis, &diagnostic),
          "WBR-without-LEA analyzes");
    check(!analysis.facts.stack_slot_analysis_unknown,
          "WBR-without-LEA stack_slot_analysis_unknown false");
    check(analysis.facts.stack_arg_reads.size() == 1 &&
              analysis.facts.stack_arg_reads[0].ebp_disp == 8 &&
              analysis.facts.stack_arg_reads[0].written_before_read,
          "WBR-without-LEA StackArgRead slot 8 written_before_read true");
    {
        const StackSlotUseFact* use = use_at(analysis, 0x0040100Bu);
        check(use != nullptr,
              "WBR-without-LEA read use fact exists");
        if (use != nullptr) {
            check(reaching_has(*use, SlotDefinitionSource::CallMayWrite,
                               0x00401003u),
                  "WBR-without-LEA reaching has CallMayWrite(call)");
            check(!use->unknown, "WBR-without-LEA read not Unknown");
        }
    }
    AbiFacts facts = abi_facts_from_analysis(analysis);
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    check(infer_auto(facts, &abi, &abi_diagnostic),
          "WBR-without-LEA ABI inference succeeds");
    check(abi.params_count == 1 && abi.params.size() == 1,
          "WBR-without-LEA params_count == 1");
    if (abi.params.size() == 1) {
        check(abi.params[0].loc.kind == Location::Kind::Stack &&
                  abi.params[0].loc.stack_off == 0 &&
                  abi.params[0].cls == AbiClass::I32 &&
                  abi.params[0].size == 4 && !abi.params[0].is_this,
              "WBR-without-LEA params[0] is stack arg0 [ebp+8]");
    }
}

// Write-then-read: writing [ebp+8] is parameter assignment, not a failure; the
// later read is still a parameter and the reaching write is ExplicitWrite.
void guard_write_then_read_param() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    const std::vector<u8> b =
        bytes_of({0x55, 0x89, 0xE5, 0xC7, 0x45, 0x08, 0x01, 0x00, 0x00,
                  0x00, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
    check(analyze(b, &analysis, &diagnostic),
          "write-then-read analyzes");
    check(!analysis.facts.stack_slot_analysis_unknown,
          "write-then-read stack_slot_analysis_unknown false");
    check(analysis.facts.stack_arg_reads.size() == 1 &&
              analysis.facts.stack_arg_reads[0].ebp_disp == 8 &&
              analysis.facts.stack_arg_reads[0].written_before_read,
          "write-then-read StackArgRead slot 8 written_before_read true");
    {
        const StackSlotUseFact* use = use_at(analysis, 0x0040100Au);
        check(use != nullptr, "write-then-read read use fact exists");
        if (use != nullptr) {
            check(reaching_has(*use, SlotDefinitionSource::ExplicitWrite,
                               0x00401003u),
                  "write-then-read reaching has ExplicitWrite(mov [ebp+8],1)");
        }
    }
    AbiFacts facts = abi_facts_from_analysis(analysis);
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    check(infer_auto(facts, &abi, &abi_diagnostic),
          "write-then-read ABI inference succeeds");
    check(abi.params_count == 1 && abi.params.size() == 1,
          "write-then-read params_count == 1");
    if (abi.params.size() == 1) {
        check(abi.params[0].loc.kind == Location::Kind::Stack &&
                  abi.params[0].loc.stack_off == 0,
              "write-then-read params[0] is stack arg0 [ebp+8]");
    }
}

// ret imm > read span: ret imm is authoritative for cleanup. No read means no
// parameters; the cleanup holes are not filled with synthetic parameters.
void guard_ret_imm_gt_read_span() {
    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    // The brief's minimal `mov eax,1; ret 4` stream is rejected by the shared
    // analyzer (frame_epilogue: ret outside the standard EBP epilogue), so the
    // smallest accepted EBP-frame form adds `pop ebp`.
    const std::vector<u8> c =
        bytes_of({0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D,
                  0xC2, 0x04, 0x00});
    check(analyze(c, &analysis, &diagnostic), "ret-4 analyzes");
    check(analysis.facts.normal_returns.size() == 1 &&
              analysis.facts.normal_returns[0].ret_imm_bytes == 4,
          "ret-4 normal_returns[0].ret_imm_bytes == 4");
    check(analysis.facts.stack_arg_reads.empty(),
          "ret-4 has no stack argument reads");
    AbiFacts facts = abi_facts_from_analysis(analysis);
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    check(infer_auto(facts, &abi, &abi_diagnostic),
          "ret-4 ABI inference succeeds");
    check(abi.params_count == 0 && abi.params.empty(),
          "ret-4 params_count == 0 (holes not filled)");
    check(abi.cleanup.owner == CleanupOwner::Callee,
          "ret-4 cleanup.owner == Callee");
    check(abi.cleanup.ret_imm_bytes == 4,
          "ret-4 cleanup.ret_imm_bytes == 4");
    check(abi.cleanup.unique_ret && abi.cleanup.normal_ret_count == 1,
          "ret-4 cleanup unique_ret / normal_ret_count == 1");
}

// Conflicting ret imm values: removing the span equality must not remove the
// unique-ret conflict check. Synthesized AbiEvidence keeps this independent of
// whether the analyzer accepts a two-return byte stream.
void guard_ret_imm_conflict() {
    AbiEvidence evidence;
    evidence.stack_base_model = StackBaseModel::EbpFrame;
    evidence.frame_known = true;
    evidence.exit_writes = RegSet::of(age::engine::abi::Reg::EAX);
    NormalReturn ret4;
    ret4.ret_imm_bytes = 4;
    NormalReturn ret8;
    ret8.ret_imm_bytes = 8;
    evidence.normal_returns = {ret4, ret8};
    const AbiInferencePolicy policy =
        make_shared_cfg_abi_policy(EcxRole::NotAParameter);
    GuestAbi abi;
    AbiInferenceError error;
    check(!infer_guest_abi(evidence, policy, &abi, &error),
          "ret imm conflict ABI inference fails");
    check(error.form == "facts_ret_imm_bytes",
          "ret imm conflict form is facts_ret_imm_bytes");
}

}  // namespace

int main() {
    guard_a_call_eax_live_out();
    guard_b_call_may_write();
    guard_c_loop_reaching();
    guard_d3_call_target_mem_read();
    guard_d2_unknown_policy();
    guard_call_defines_ecx_edx();
    guard_frameless_no_stack();
    guard_save_push();
    guard_wbr_without_lea();
    guard_write_then_read_param();
    guard_ret_imm_gt_read_span();
    guard_ret_imm_conflict();
    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine-abi-liveness guard: all checks passed\n");
    return 0;
}
