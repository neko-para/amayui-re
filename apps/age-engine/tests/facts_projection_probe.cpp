// Module 03 R2 S1a probe: canonical FunctionFacts, FunctionAnalysis
// identity/windows, abi_facts_from_analysis pure projection,
// analysis_matches_entry, shared-analyzer canonical fact recording, and the
// canonical -> 05 FrameAccessFact bridge.
//
// Include-order contract check: analysis_projection.h / abi_facts.h are
// included before validator.h; the projection header must not pull the
// validator (or form an include cycle).
#include "codegen/analysis_projection.h"
#include "codegen/abi_facts.h"
#include "codegen/validator.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/frame_access_bridge.h"
#include "codegen/ir.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::u32;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::AbiClass;
using age::engine::abi::CleanupOwner;
using age::engine::abi::RetKind;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::AbiFactsScope;
using age::engine::codegen::BranchFact;
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallReturnUseFact;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::CfgBlockFact;
using age::engine::codegen::EhFactsExclusion;
using age::engine::codegen::EhFactsExclusionKind;
using age::engine::codegen::EhFramePrologueFacts;
using age::engine::codegen::EhRegionFacts;
using age::engine::codegen::FrameAccessFact;
using age::engine::codegen::FrameAccessKind;
using age::engine::codegen::FrameAccessResolution;
using age::engine::codegen::FrameLocalAlias;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionFacts;
using age::engine::codegen::Gpr32;
using age::engine::codegen::LeaFact;
using age::engine::codegen::LocalSlotFact;
using age::engine::codegen::MemoryRead;
using age::engine::codegen::MemoryWrite;
using age::engine::codegen::NormalReturn;
using age::engine::codegen::ReturnOutputFact;
using age::engine::codegen::ReturnSourceKind;
using age::engine::codegen::SavedRestored;
using age::engine::codegen::SegmentAccessFact;
using age::engine::codegen::StackArgRead;
using age::engine::codegen::StackBaseModel;
using age::engine::codegen::abi_facts_from_analysis;
using age::engine::codegen::analysis_matches_entry;
using age::engine::codegen::frame_plan_accesses_from_facts;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

std::span<const u8> code_of(std::initializer_list<u8> bytes) {
    return std::span<const u8>(bytes.begin(), bytes.size());
}

bool same_call_args(const std::vector<CallArgFact>& a,
                    const std::vector<CallArgFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const CallArgFact& x = a[i];
        const CallArgFact& y = b[i];
        if (x.kind != y.kind || x.gpr != y.gpr || x.imm != y.imm ||
            x.stack_disp != y.stack_disp || x.source_ea != y.source_ea ||
            x.width_bits != y.width_bits || x.stack_off != y.stack_off) {
            return false;
        }
    }
    return true;
}

bool same_call_site(const CallSiteFact& a, const CallSiteFact& b) {
    if (a.ea != b.ea || a.kind != b.kind || a.target_ea != b.target_ea ||
        a.target_reg != b.target_reg ||
        a.target_has_base != b.target_has_base ||
        a.target_base != b.target_base ||
        a.target_has_index != b.target_has_index ||
        a.target_index != b.target_index ||
        a.target_scale != b.target_scale ||
        a.target_disp != b.target_disp ||
        a.caller_saved_writes != b.caller_saved_writes ||
        !same_call_args(a.args, b.args) ||
        a.args_across_ecx_setup != b.args_across_ecx_setup ||
        a.args_across_value_computation != b.args_across_value_computation ||
        a.has_cleanup != b.has_cleanup || a.cleanup_ea != b.cleanup_ea ||
        a.cleanup_bytes != b.cleanup_bytes ||
        a.fallthrough_ea != b.fallthrough_ea ||
        a.in_eh_funclet != b.in_eh_funclet ||
        a.return_consumption_analyzed != b.return_consumption_analyzed ||
        a.return_consumed.size() != b.return_consumed.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.return_consumed.size(); ++i) {
        if (a.return_consumed[i].reg != b.return_consumed[i].reg ||
            a.return_consumed[i].use_ea != b.return_consumed[i].use_ea) {
            return false;
        }
    }
    return true;
}

bool same_call_sites(const std::vector<CallSiteFact>& a,
                     const std::vector<CallSiteFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!same_call_site(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

bool same_alias(const FrameLocalAlias& a, const FrameLocalAlias& b) {
    return a.ebp_disp == b.ebp_disp && a.has_index == b.has_index &&
           a.index == b.index && a.scale == b.scale &&
           a.stack_arg == b.stack_arg && a.lea_eas == b.lea_eas;
}

bool same_alias_list(const std::vector<FrameLocalAlias>& a,
                     const std::vector<FrameLocalAlias>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!same_alias(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

bool same_return_output(const ReturnOutputFact& a,
                        const ReturnOutputFact& b) {
    return a.ret_ea == b.ret_ea && a.reg == b.reg && a.source == b.source &&
           a.source_ea == b.source_ea &&
           a.fully_defined == b.fully_defined;
}

bool same_return_outputs(const std::vector<ReturnOutputFact>& a,
                         const std::vector<ReturnOutputFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!same_return_output(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

bool same_prologue(const EhFramePrologueFacts& a,
                   const EhFramePrologueFacts& b) {
    return a.push_minus_one_ea == b.push_minus_one_ea &&
           a.push_handler_ea == b.push_handler_ea &&
           a.handler_push_imm == b.handler_push_imm &&
           a.fs0_read_ea == b.fs0_read_ea &&
           a.fs0_push_ea == b.fs0_push_ea &&
           a.node_lea_ea == b.node_lea_ea &&
           a.node_ebp_disp == b.node_ebp_disp &&
           a.fs0_write_ea == b.fs0_write_ea &&
           a.esp_capture_ea == b.esp_capture_ea &&
           a.esp_capture_ebp_disp == b.esp_capture_ebp_disp;
}

bool same_exclusions(const std::vector<EhFactsExclusion>& a,
                     const std::vector<EhFactsExclusion>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].begin != b[i].begin || a[i].end != b[i].end ||
            a[i].kind != b[i].kind) {
            return false;
        }
    }
    return true;
}

bool same_frame_access(const FrameAccessFact& a, const FrameAccessFact& b) {
    return a.source_ea == b.source_ea && a.kind == b.kind &&
           a.base == b.base && a.disp == b.disp &&
           a.has_index == b.has_index && a.index == b.index &&
           a.scale == b.scale && a.width_bits == b.width_bits &&
           a.resolution == b.resolution &&
           a.dynamic_address == b.dynamic_address &&
           a.fail_closed == b.fail_closed &&
           a.has_envelope == b.has_envelope &&
           a.envelope_low_disp == b.envelope_low_disp &&
           a.envelope_span_bytes == b.envelope_span_bytes &&
           a.esp_value_known == b.esp_value_known &&
           a.esp_value_disp == b.esp_value_disp &&
           a.stack_arg == b.stack_arg;
}

CallSiteFact make_full_call_site() {
    CallSiteFact call;
    call.ea = 0x7000B000u;
    call.kind = CallTargetKind::Memory;
    call.target_ea = 0x7000B100u;
    call.target_reg = Reg::ECX;
    call.target_has_base = true;
    call.target_base = Reg::EBX;
    call.target_has_index = true;
    call.target_index = Reg::ESI;
    call.target_scale = 4;
    call.target_disp = 0x1234;
    call.caller_saved_writes = RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);
    CallArgFact gpr_arg;
    gpr_arg.kind = CallArgFact::Kind::Gpr;
    gpr_arg.gpr = Gpr32::Eax;
    gpr_arg.source_ea = 0x7000AFFEu;
    gpr_arg.width_bits = 32;
    gpr_arg.stack_off = 0;
    call.args.push_back(gpr_arg);
    CallArgFact imm_arg;
    imm_arg.kind = CallArgFact::Kind::Imm32;
    imm_arg.gpr = Gpr32::Ecx;
    imm_arg.imm = 0x42u;
    imm_arg.source_ea = 0x7000AFFFu;
    imm_arg.width_bits = 32;
    imm_arg.stack_off = 4;
    call.args.push_back(imm_arg);
    CallArgFact stack_arg;
    stack_arg.kind = CallArgFact::Kind::StackArg;
    stack_arg.stack_disp = 12;
    stack_arg.source_ea = 0x7000AFFDu;
    stack_arg.width_bits = 32;
    stack_arg.stack_off = 8;
    call.args.push_back(stack_arg);
    call.args_across_ecx_setup = true;
    call.args_across_value_computation = true;
    call.has_cleanup = true;
    call.cleanup_ea = 0x7000B002u;
    call.cleanup_bytes = 8;
    call.fallthrough_ea = 0x7000B005u;
    call.in_eh_funclet = true;
    call.return_consumed.push_back(CallReturnUseFact{Reg::EAX, 0x7000B006u});
    call.return_consumption_analyzed = true;
    return call;
}

FunctionAnalysis make_full_projection_fixture() {
    FunctionAnalysis analysis;
    analysis.function_ea = 0x7000A000u;
    analysis.normal_ranges = {
        CodeRange{0x7000A000u, 0x7000A010u, 5, RangeRole::NormalBody},
        CodeRange{0x7000A020u, 0x7000A030u, 5, RangeRole::NormalBody},
    };
    analysis.excluded_ranges.push_back(
        EhFactsExclusion{0x7000A010u, 0x7000A020u,
                         EhFactsExclusionKind::Handler});
    FunctionFacts& facts = analysis.facts;
    facts.stack_base_model = StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    facts.entry_live_in = RegSet::of(Reg::ECX);
    facts.exit_writes = RegSet::of(Reg::EAX);
    facts.return_defs = RegSet::of(Reg::EAX).with(Reg::EBX);
    facts.prologue_setup_writes = RegSet::of(Reg::EDX);
    facts.stack_arg_reads.push_back(StackArgRead{
        0, 32, false, false, false, true, 8});
    facts.local_slots.push_back(LocalSlotFact{-0x10, 32});
    facts.memory_reads.push_back(MemoryRead{
        0x7000A004u, Reg::EBX, 0x10u, 32, true, Reg::ECX, 4});
    facts.memory_writes.push_back(MemoryWrite{
        0x7000A008u, Reg::EBX, 0xFFFFFFF0u, 32, false, Reg::NONE, 1});
    facts.saved_restored.push_back(
        SavedRestored{Reg::EBX, 0x7000A001u, {0x7000A00Eu}});
    facts.normal_returns.push_back(NormalReturn{0x7000A00Fu, 0, false});
    facts.branches.push_back(
        BranchFact{0x7000A003u, 0x7000A008u, false, age::engine::codegen::Cond::None});
    facts.cfg_blocks.push_back(
        CfgBlockFact{0x7000A000u, 0x7000A010u, {0x7000A020u}});
    facts.arg_address_taken.push_back(0x7000A200u);
    facts.flags_read = 0x1;
    facts.flags_written = 0x3;
    facts.flags_undefined = 0x4;

    facts.call_sites.push_back(make_full_call_site());
    facts.frame_local_aliases.push_back(
        FrameLocalAlias{-0x20, true, Reg::ECX, 4, false, {0x7000A00Cu}});
    facts.return_outputs.push_back(ReturnOutputFact{
        0x7000A00Fu, Reg::EAX, ReturnSourceKind::Explicit, 0x7000A00Au, true});

    facts.eh_region.has_eh_frame_prologue = true;
    facts.eh_region.prologue.push_minus_one_ea = 0x7000A010u;
    facts.eh_region.prologue.push_handler_ea = 0x7000A015u;
    facts.eh_region.prologue.handler_push_imm = 0xCAFEu;
    facts.eh_region.prologue.fs0_read_ea = 0x7000A016u;
    facts.eh_region.prologue.fs0_push_ea = 0x7000A018u;
    facts.eh_region.prologue.node_lea_ea = 0x7000A01Au;
    facts.eh_region.prologue.node_ebp_disp = -0x18;
    facts.eh_region.prologue.fs0_write_ea = 0x7000A01Cu;
    facts.eh_region.prologue.esp_capture_ea = 0x7000A01Eu;
    facts.eh_region.prologue.esp_capture_ebp_disp = -0x1C;
    // Deliberately stale mirror: projection must take windows from the
    // FunctionAnalysis identity, not from this copy.
    facts.eh_region.normal_code_windows.push_back(
        CodeRange{0x1u, 0x2u, 9, RangeRole::NormalBody});
    facts.eh_region.excluded_ranges.push_back(
        EhFactsExclusion{0x3u, 0x4u, EhFactsExclusionKind::Other});

    facts.frame_accesses.push_back(FrameAccessFact{
        0x7000A004u, FrameAccessKind::Read, Reg::EBP, -0x10, false,
        Reg::NONE, 1, 32, FrameAccessResolution::Fixed, false, false, false,
        0, 0, false, 0, false});
    facts.lea_facts.push_back(LeaFact{0x7000A00Au, Reg::EAX, true, Reg::EBP,
                                      false, Reg::NONE, 1, -0x10, true, false,
                                      -0x10});
    facts.segment_accesses.push_back(SegmentAccessFact{
        0x7000A016u, SegmentAccessFact::Segment::Fs,
        SegmentAccessFact::Access::Read, 0, 32, Reg::EAX, true});
    return analysis;
}

void test_projection_field_by_field() {
    const FunctionAnalysis analysis = make_full_projection_fixture();
    const FunctionEntry entry = [&]() {
        FunctionEntry e;
        e.ea = analysis.function_ea;
        e.ranges = analysis.normal_ranges;
        return e;
    }();
    CHECK(analysis_matches_entry(analysis, entry));

    const AbiFacts out = abi_facts_from_analysis(analysis);
    CHECK(out.scope == AbiFactsScope::UnifiedFunction);
    CHECK(out.stack_base_model == analysis.facts.stack_base_model);
    CHECK(out.frame_unknown == analysis.facts.frame_unknown);
    CHECK(out.entry_live_in == analysis.facts.entry_live_in);
    CHECK(out.exit_writes == analysis.facts.exit_writes);
    CHECK(out.exit_writes == RegSet::of(Reg::EAX));
    CHECK(!out.exit_writes.contains(Reg::EDX));  // prologue setup not ABI
    CHECK(!out.exit_writes.contains(Reg::EBX));  // return_defs not ABI
    CHECK(!out.exit_writes.contains(Reg::ECX));  // call clobber not ABI
    CHECK(out.normal_returns == analysis.facts.normal_returns);
    CHECK(out.stack_arg_reads == analysis.facts.stack_arg_reads);
    CHECK(out.memory_writes == analysis.facts.memory_writes);
    CHECK(out.memory_reads == analysis.facts.memory_reads);
    CHECK(out.arg_address_taken == analysis.facts.arg_address_taken);
    CHECK(out.saved_restored == analysis.facts.saved_restored);
    CHECK(out.cfg_blocks == analysis.facts.cfg_blocks);
    CHECK(out.branches == analysis.facts.branches);
    CHECK(out.flags_read == analysis.facts.flags_read);
    CHECK(out.flags_written == analysis.facts.flags_written);
    CHECK(same_call_sites(out.call_sites, analysis.facts.call_sites));
    CHECK(out.call_sites.size() == 1);
    if (out.call_sites.size() == 1) {
        CHECK(out.call_sites[0].args.size() == 3);
        if (out.call_sites[0].args.size() == 3) {
            CHECK(out.call_sites[0].args[2].kind ==
                  CallArgFact::Kind::StackArg);
            CHECK(out.call_sites[0].args[2].stack_disp == 12);
        }
    }
    CHECK(same_alias_list(out.frame_local_aliases,
                          analysis.facts.frame_local_aliases));
    CHECK(same_return_outputs(out.return_outputs,
                              analysis.facts.return_outputs));
    CHECK(out.eh_region.has_eh_frame_prologue ==
          analysis.facts.eh_region.has_eh_frame_prologue);
    CHECK(same_prologue(out.eh_region.prologue,
                        analysis.facts.eh_region.prologue));
    // Projection takes the window identity from FunctionAnalysis, overriding
    // the stale facts.eh_region mirror.
    CHECK(out.eh_region.normal_code_windows == analysis.normal_ranges);
    CHECK(same_exclusions(out.eh_region.excluded_ranges,
                          analysis.excluded_ranges));
    CHECK(out.eh_region.normal_code_windows !=
          analysis.facts.eh_region.normal_code_windows);

    // Input must not be modified.
    CHECK(analysis.function_ea == 0x7000A000u);
    CHECK(analysis.normal_ranges.size() == 2);
    CHECK(analysis.facts.exit_writes == RegSet::of(Reg::EAX));
    CHECK(analysis.facts.eh_region.normal_code_windows.size() == 1);
    CHECK(analysis.facts.eh_region.normal_code_windows[0].begin == 0x1u);
    CHECK(analysis.facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::EBX));

    // Identity / window binding checks (no decode).
    FunctionEntry bad = entry;
    bad.ea = 0x7000A001u;
    CHECK(!analysis_matches_entry(analysis, bad));
    bad = entry;
    bad.ranges[0].end += 1;
    CHECK(!analysis_matches_entry(analysis, bad));
    bad = entry;
    bad.ranges.pop_back();
    CHECK(!analysis_matches_entry(analysis, bad));
    bad = entry;
    bad.ranges.push_back(
        CodeRange{0x7000A030u, 0x7000A040u, 5, RangeRole::NormalBody});
    CHECK(!analysis_matches_entry(analysis, bad));
    FunctionAnalysis empty_windows = analysis;
    empty_windows.normal_ranges.clear();
    CHECK(!analysis_matches_entry(empty_windows, entry));
}

bool analyze_shared_fixture(FunctionAnalysis* analysis, Diagnostic* diagnostic,
                            guest_ea ea = 0x70005000u) {
    // push ebp; mov ebp,esp; sub esp,8; mov eax,1;
    // mov [ebp-4],eax; mov [ebp-5],al; mov ecx,[ebp-4]; mov cl,[ebp-5];
    // mov edx,[ebp+8]; pop ebp; ret
    return age::engine::codegen::analyze_function(
        code_of({0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0xB8, 0x01, 0x00, 0x00,
                 0x00, 0x89, 0x45, 0xFC, 0x88, 0x45, 0xFB, 0x8B, 0x4D, 0xFC,
                 0x8A, 0x4D, 0xFB, 0x8B, 0x55, 0x08, 0x5D, 0xC3}),
        ea, analysis, diagnostic);
}

void test_shared_analyzer_canonical_facts() {
    constexpr guest_ea kEa = 0x70005000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_shared_fixture(&analysis, &diagnostic));
    CHECK(diagnostic.code.empty());
    CHECK(analysis.function_ea == kEa);
    CHECK(analysis.excluded_ranges.empty());
    CHECK(analysis.normal_ranges.size() == 1);
    if (analysis.normal_ranges.size() == 1) {
        CHECK(analysis.normal_ranges[0].begin == kEa);
        CHECK(analysis.normal_ranges[0].end == kEa + 0x1Cu);
        CHECK(analysis.normal_ranges[0].role == RangeRole::NormalBody);
    }

    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    CHECK(facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    // Body writes are not prologue setup writes.
    CHECK(facts.prologue_setup_writes.mask() == 0);
    CHECK(facts.lea_facts.empty());
    CHECK(facts.segment_accesses.empty());
    // This fixture has no call: canonical call_sites stays empty.
    CHECK(facts.call_sites.empty());
    // R2 S2a: one normal return x six non-frame GPRs.
    CHECK(facts.return_outputs.size() == 6);
    if (facts.return_outputs.size() == 6) {
        const ReturnOutputFact& eax = facts.return_outputs[0];
        CHECK(eax.ret_ea == kEa + 0x1Bu);
        CHECK(eax.reg == Reg::EAX);
        CHECK(eax.source == ReturnSourceKind::Explicit);
        CHECK(eax.source_ea == kEa + 6u);
        CHECK(eax.fully_defined);
        const ReturnOutputFact& ecx = facts.return_outputs[1];
        CHECK(ecx.reg == Reg::ECX);
        CHECK(ecx.source == ReturnSourceKind::Explicit);
        // Last writer of ECX is the 8-bit mov cl,[ebp-5] at +0x14 (the
        // earlier 32-bit mov ecx,[ebp-4] at +0x11 defines the other bytes).
        CHECK(ecx.source_ea == kEa + 0x14u);
        CHECK(ecx.fully_defined);
        const ReturnOutputFact& edx = facts.return_outputs[2];
        CHECK(edx.reg == Reg::EDX);
        CHECK(edx.source == ReturnSourceKind::Explicit);
        CHECK(edx.source_ea == kEa + 0x17u);
        CHECK(edx.fully_defined);
        const ReturnOutputFact& ebx = facts.return_outputs[3];
        CHECK(ebx.reg == Reg::EBX);
        CHECK(ebx.source == ReturnSourceKind::Incoming);
        CHECK(!ebx.fully_defined);
        const ReturnOutputFact& esi = facts.return_outputs[4];
        CHECK(esi.reg == Reg::ESI);
        CHECK(esi.source == ReturnSourceKind::Incoming);
        CHECK(!esi.fully_defined);
        const ReturnOutputFact& edi = facts.return_outputs[5];
        CHECK(edi.reg == Reg::EDI);
        CHECK(edi.source == ReturnSourceKind::Incoming);
        CHECK(!edi.fully_defined);
    }
    CHECK(facts.eh_region.has_eh_frame_prologue == false);
    CHECK(facts.eh_region.normal_code_windows == analysis.normal_ranges);
    CHECK(facts.eh_region.excluded_ranges.empty());

    CHECK(facts.frame_accesses.size() == 5);
    if (facts.frame_accesses.size() == 5) {
        const auto& a0 = facts.frame_accesses[0];
        CHECK(a0.source_ea == kEa + 0x0Bu);
        CHECK(a0.kind == FrameAccessKind::Write);
        CHECK(a0.base == Reg::EBP);
        CHECK(a0.disp == -4);
        CHECK(a0.width_bits == 32);
        CHECK(a0.has_index == false);
        CHECK(a0.resolution == FrameAccessResolution::Fixed);
        CHECK(a0.dynamic_address == false);
        CHECK(a0.fail_closed == false);
        CHECK(a0.stack_arg == false);

        const auto& a1 = facts.frame_accesses[1];
        CHECK(a1.source_ea == kEa + 0x0Eu);
        CHECK(a1.kind == FrameAccessKind::Write);
        CHECK(a1.disp == -5);
        CHECK(a1.width_bits == 8);

        const auto& a2 = facts.frame_accesses[2];
        CHECK(a2.source_ea == kEa + 0x11u);
        CHECK(a2.kind == FrameAccessKind::Read);
        CHECK(a2.disp == -4);
        CHECK(a2.width_bits == 32);

        const auto& a3 = facts.frame_accesses[3];
        CHECK(a3.source_ea == kEa + 0x14u);
        CHECK(a3.kind == FrameAccessKind::Read);
        CHECK(a3.disp == -5);
        CHECK(a3.width_bits == 8);

        const auto& a4 = facts.frame_accesses[4];
        CHECK(a4.source_ea == kEa + 0x17u);
        CHECK(a4.kind == FrameAccessKind::Read);
        CHECK(a4.disp == 8);
        CHECK(a4.width_bits == 32);
        CHECK(a4.stack_arg == true);
    }

    // Projection of actually analyzed shared facts.
    const AbiFacts projected = abi_facts_from_analysis(analysis);
    CHECK(projected.scope == AbiFactsScope::UnifiedFunction);
    CHECK(projected.exit_writes == facts.exit_writes);
    CHECK(projected.entry_live_in == facts.entry_live_in);
    CHECK(projected.stack_arg_reads == facts.stack_arg_reads);
    CHECK(projected.eh_region.normal_code_windows == analysis.normal_ranges);
    CHECK(projected.eh_region.has_eh_frame_prologue == false);
    CHECK(same_call_sites(projected.call_sites, facts.call_sites));
    CHECK(same_return_outputs(projected.return_outputs,
                              facts.return_outputs));

    // 02 generic inference succeeds on the projected shared EBP facts.
    GuestAbi abi;
    Diagnostic inference_diagnostic;
    CHECK(age::engine::abi::infer_generic_abi_from_facts(
        projected, kEa, age::engine::abi::EcxRole::NotAParameter, &abi,
        &inference_diagnostic));
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        CHECK(abi.params[0].loc.stack_off == 0);
        CHECK(abi.params[0].cls == AbiClass::I32);
    }
    CHECK(abi.ret.kind == RetKind::I32);
    CHECK(abi.ret.regs == RegSet::of(Reg::EAX));
    CHECK(abi.writes ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));

    // Multi-range overload stores the caller's normalized windows verbatim.
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0xB8,
                                  0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
    const std::vector<CodeRange> ranges = {
        CodeRange{kEa, kEa + 3u, 7, RangeRole::NormalBody},
        CodeRange{kEa + 3u, kEa + static_cast<guest_ea>(code.size()), 7,
                  RangeRole::NormalBody},
    };
    FunctionAnalysis multi;
    Diagnostic multi_diag;
    CHECK(age::engine::codegen::analyze_function(
        std::span<const u8>(code), kEa,
        std::span<const CodeRange>(ranges), &multi, &multi_diag));
    CHECK(multi.function_ea == kEa);
    CHECK(multi.normal_ranges == ranges);
    CHECK(multi.excluded_ranges.empty());
    CHECK(multi.facts.eh_region.normal_code_windows == ranges);
    CHECK(multi.facts.frame_accesses.empty());
    FunctionEntry multi_entry;
    multi_entry.ea = kEa;
    multi_entry.ranges = ranges;
    CHECK(analysis_matches_entry(multi, multi_entry));
}

void test_shared_call_sites_projection() {
    constexpr guest_ea kEa = 0x70005800u;
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; push eax; call next;
    // add esp,4; pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(age::engine::codegen::analyze_function(
        code_of({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50, 0xE8, 0x00, 0x00,
                 0x00, 0x00, 0x83, 0xC4, 0x04, 0x5D, 0xC3}),
        kEa, &analysis, &diagnostic));
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.call_sites.size() == 1);
    if (facts.call_sites.size() == 1) {
        const CallSiteFact& site = facts.call_sites[0];
        CHECK(site.ea == kEa + 7u);
        CHECK(site.kind == CallTargetKind::Direct);
        CHECK(site.target_ea == kEa + 0x0Cu);
        CHECK(site.args.size() == 1);
        if (site.args.size() == 1) {
            CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
            CHECK(site.args[0].gpr == Gpr32::Eax);
            CHECK(site.args[0].source_ea == kEa + 6u);
            CHECK(site.args[0].stack_off == 0u);
        }
        CHECK(site.has_cleanup);
        CHECK(site.cleanup_ea == kEa + 0x0Cu);
        CHECK(site.cleanup_bytes == 4u);
        CHECK(site.fallthrough_ea == kEa + 0x0Cu);
        CHECK(site.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    }
    // Explicit body write remains in exit_writes; call clobber contributes
    // only to return_defs.
    CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
    CHECK(facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    CHECK(facts.entry_live_in.mask() == 0);

    const AbiFacts projected = abi_facts_from_analysis(analysis);
    CHECK(same_call_sites(projected.call_sites, facts.call_sites));
    CHECK(same_return_outputs(projected.return_outputs,
                              facts.return_outputs));
    CHECK(projected.exit_writes == facts.exit_writes);
    CHECK(projected.return_outputs.size() == 6);
}

void test_synthetic_eh_projection_and_inference() {
    FunctionAnalysis analysis;
    analysis.function_ea = 0x7000C000u;
    analysis.normal_ranges.push_back(
        CodeRange{0x7000C000u, 0x7000C020u, 2, RangeRole::NormalBody});
    FunctionFacts& facts = analysis.facts;
    facts.stack_base_model = StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    facts.exit_writes = RegSet::of(Reg::EAX);
    facts.return_defs = RegSet::of(Reg::EAX);
    facts.normal_returns.push_back(NormalReturn{0x7000C01Fu, 0, false});
    facts.stack_arg_reads.push_back(StackArgRead{
        0, 32, false, false, false, true, 8});
    facts.stack_arg_reads.push_back(StackArgRead{
        0, 32, false, false, false, true, 12});
    facts.call_sites.push_back(make_full_call_site());
    facts.eh_region.has_eh_frame_prologue = true;
    facts.eh_region.prologue.handler_push_imm = 0xBEEFu;
    facts.eh_region.prologue.node_ebp_disp = -0x118;
    // Stale mirror again: projection must use analysis.normal_ranges.
    facts.eh_region.normal_code_windows.push_back(
        CodeRange{0x1234u, 0x1238u, 1, RangeRole::NormalBody});

    const AbiFacts facts2 = abi_facts_from_analysis(analysis);
    CHECK(facts2.scope == AbiFactsScope::UnifiedFunction);
    CHECK(facts2.eh_region.normal_code_windows == analysis.normal_ranges);
    CHECK(facts2.eh_region.has_eh_frame_prologue);
    CHECK(facts2.eh_region.prologue.handler_push_imm == 0xBEEFu);
    CHECK(same_call_sites(facts2.call_sites, facts.call_sites));

    GuestAbi abi;
    Diagnostic diagnostic;
    CHECK(age::engine::abi::infer_generic_abi_from_facts(
        facts2, analysis.function_ea, age::engine::abi::EcxRole::NotAParameter,
        &abi, &diagnostic));
    CHECK(abi.params.size() == 2);
    if (abi.params.size() == 2) {
        CHECK(abi.params[0].loc.stack_off == 0);
        CHECK(abi.params[1].loc.stack_off == 4);
    }
    // The call-site clobber set is not ABI evidence.
    CHECK(abi.writes == RegSet::of(Reg::EAX));
    CHECK(abi.cleanup.owner == CleanupOwner::Caller);
}

void test_eh_push_cookie_projection() {
    // Real analyze_function over a synthetic EH push-cookie fixture: the
    // ABI projection must match the analyzer facts field by field.
    constexpr guest_ea kEa = 0x700B1000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool ok = age::engine::codegen::analyze_function(
        code_of({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x02, 0x99, 0x51, 0x00,
                 0x64, 0xA1, 0, 0, 0, 0, 0x50, 0x83, 0xEC, 0x20,
                 0x53, 0x56, 0x57, 0xA1, 0x68, 0x9A, 0x55, 0x00, 0x33, 0xC5,
                 0x50, 0x8D, 0x45, 0xF4, 0x64, 0xA3, 0, 0, 0, 0,
                 0xB8, 0x01, 0, 0, 0, 0x8B, 0x4D, 0xF4, 0x64, 0x89, 0x0D, 0, 0,
                 0, 0, 0x59, 0x5F, 0x5E, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3}),
        kEa, &analysis, &diagnostic);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL EH push-cookie projection: code=%s form=%s "
                     "reason=%s\n",
                     diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return;
    }
    const FunctionFacts& facts = analysis.facts;
    const AbiFacts projected = abi_facts_from_analysis(analysis);
    CHECK(projected.scope == AbiFactsScope::UnifiedFunction);
    CHECK(facts.eh_region.has_eh_frame_prologue);
    CHECK(projected.eh_region.has_eh_frame_prologue);
    CHECK(same_prologue(projected.eh_region.prologue,
                        facts.eh_region.prologue));
    const EhFramePrologueFacts& prologue = projected.eh_region.prologue;
    CHECK(prologue.push_minus_one_ea == kEa + 3u);
    CHECK(prologue.push_handler_ea == kEa + 5u);
    CHECK(prologue.handler_push_imm == 0x00519902u);
    CHECK(prologue.fs0_read_ea == kEa + 0x0Au);
    CHECK(prologue.fs0_push_ea == kEa + 0x10u);
    CHECK(prologue.node_lea_ea == kEa + 0x1Fu);
    CHECK(prologue.node_ebp_disp == -0xC);
    CHECK(prologue.fs0_write_ea == kEa + 0x22u);

    CHECK(projected.entry_live_in == facts.entry_live_in);
    CHECK(projected.entry_live_in.mask() == 0);
    CHECK(!projected.entry_live_in.contains(Reg::EAX));
    CHECK(projected.exit_writes == facts.exit_writes);
    CHECK(projected.exit_writes.contains(Reg::EAX));
    CHECK(projected.saved_restored == facts.saved_restored);
    RegSet saved;
    for (const SavedRestored& item : projected.saved_restored) {
        saved.add(item.reg);
        CHECK(!item.restore_eas.empty());
    }
    CHECK(saved == RegSet::of(Reg::EBX).with(Reg::ESI).with(Reg::EDI));
    CHECK(!saved.contains(Reg::EAX));
    CHECK(projected.flags_read == facts.flags_read);
    CHECK(projected.flags_written == facts.flags_written);
    CHECK(same_call_sites(projected.call_sites, facts.call_sites));
    CHECK(same_return_outputs(projected.return_outputs,
                              facts.return_outputs));
    CHECK(projected.eh_region.normal_code_windows == analysis.normal_ranges);

    bool has_gs_local_slot = false;
    for (const LocalSlotFact& slot : facts.local_slots) {
        if (slot.ebp_disp == -0x14) {
            has_gs_local_slot = true;
        }
    }
    CHECK(!has_gs_local_slot);
}

// Standard EBP leave epilogue projects through the existing canonical facts:
// no entry live-in, no added exit/return definitions, no frame access or LEA.
void test_leave_epilogue_projection() {
    constexpr guest_ea kEa = 0x70007800u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(age::engine::codegen::analyze_function(
        code_of({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC9, 0xC3}), kEa,
        &analysis, &diagnostic));
    CHECK(diagnostic.code.empty());
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
    CHECK(facts.return_defs == RegSet::of(Reg::EAX));
    CHECK(facts.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(facts.normal_returns.size() == 1);
    if (facts.normal_returns.size() == 1) {
        CHECK(facts.normal_returns[0].ea == kEa + 7u);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
    }
    CHECK(facts.frame_accesses.size() == 1);
    if (facts.frame_accesses.size() == 1) {
        CHECK(facts.frame_accesses[0].source_ea == kEa + 3u);
        CHECK(facts.frame_accesses[0].kind == FrameAccessKind::Read);
        CHECK(facts.frame_accesses[0].disp == 8);
    }
    CHECK(facts.lea_facts.empty());
    CHECK(facts.saved_restored.empty());
    CHECK(facts.call_sites.empty());

    const AbiFacts projected = abi_facts_from_analysis(analysis);
    CHECK(projected.scope == AbiFactsScope::UnifiedFunction);
    CHECK(projected.entry_live_in.mask() == 0);
    CHECK(projected.exit_writes == facts.exit_writes);
    CHECK(projected.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!projected.frame_unknown);
    CHECK(projected.stack_arg_reads == facts.stack_arg_reads);
    CHECK(projected.saved_restored.empty());
    CHECK(projected.call_sites.empty());
    CHECK(same_return_outputs(projected.return_outputs,
                              facts.return_outputs));
}

// Function-entry MSVC hotpatch nop projects through the existing canonical
// facts: no EDI entry live-in/exit write and no ABI pollution.
void test_hotpatch_entry_projection() {
    constexpr guest_ea kEa = 0x70007900u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(age::engine::codegen::analyze_function(
        code_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC9, 0xC3}),
        kEa, &analysis, &diagnostic));
    CHECK(diagnostic.code.empty());
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(!facts.entry_live_in.contains(Reg::EDI));
    CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
    CHECK(!facts.exit_writes.contains(Reg::EDI));
    CHECK(facts.prologue_setup_writes.mask() == 0);
    CHECK(facts.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(facts.normal_returns.size() == 1);
    if (facts.normal_returns.size() == 1) {
        CHECK(facts.normal_returns[0].ea == kEa + 9u);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
    }
    CHECK(facts.stack_arg_reads.size() == 1);
    if (facts.stack_arg_reads.size() == 1) {
        CHECK(facts.stack_arg_reads[0].ebp_disp == 8u);
        CHECK(facts.stack_arg_reads[0].width_bits == 32);
    }
    CHECK(facts.saved_restored.empty());
    CHECK(facts.call_sites.empty());

    const AbiFacts projected = abi_facts_from_analysis(analysis);
    CHECK(projected.scope == AbiFactsScope::UnifiedFunction);
    CHECK(projected.entry_live_in.mask() == 0);
    CHECK(!projected.entry_live_in.contains(Reg::EDI));
    CHECK(projected.exit_writes == RegSet::of(Reg::EAX));
    CHECK(projected.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!projected.frame_unknown);
    CHECK(projected.stack_arg_reads == facts.stack_arg_reads);
    CHECK(projected.saved_restored.empty());
    CHECK(projected.call_sites.empty());
    CHECK(same_return_outputs(projected.return_outputs,
                              facts.return_outputs));
}

void test_failure_atomicity_and_window_contract() {
    FunctionAnalysis sentinel;
    sentinel.function_ea = 0xDEADBEEFu;
    sentinel.normal_ranges.push_back(
        CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
    sentinel.excluded_ranges.push_back(
        EhFactsExclusion{0x3333u, 0x4444u, EhFactsExclusionKind::Handler});
    sentinel.facts.exit_writes = RegSet::of(Reg::EDI);
    sentinel.facts.frame_accesses.push_back(FrameAccessFact{
        0x9999u, FrameAccessKind::Read, Reg::EBP, -4, false, Reg::NONE, 1,
        32, FrameAccessResolution::Fixed, false, false, false, 0, 0, false, 0,
        false});
    const FunctionAnalysis before = sentinel;
    const std::size_t before_insns = sentinel.cfg.insns.size();

    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0xB8,
                                  0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
    const guest_ea ea = 0x70006000u;
    // Window contract failure: first range does not begin at the entry.
    const std::vector<CodeRange> bad_ranges = {
        CodeRange{ea + 1u, ea + static_cast<guest_ea>(code.size()), 0,
                  RangeRole::NormalBody}};
    Diagnostic diagnostic;
    CHECK(!age::engine::codegen::analyze_function(
        std::span<const u8>(code), ea,
        std::span<const CodeRange>(bad_ranges), &sentinel, &diagnostic));
    CHECK(diagnostic.code == "gen.layout_mismatch");
    CHECK(diagnostic.form.has_value() &&
          diagnostic.form.value() == "gen_function_range");
    CHECK(!diagnostic.insn_ea.has_value());
    CHECK(diagnostic.fn_ea == ea);
    CHECK(sentinel.function_ea == before.function_ea);
    CHECK(sentinel.normal_ranges == before.normal_ranges);
    CHECK(sentinel.excluded_ranges.size() == before.excluded_ranges.size());
    CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
    CHECK(sentinel.facts.frame_accesses.size() ==
          before.facts.frame_accesses.size());
    CHECK(sentinel.cfg.insns.size() == before_insns);

    // Instruction failure (div eax is outside the union table) leaves *out
    // untouched. (R2 S2a: indirect call eax is accepted by the union table;
    // leave is now a standard-EBP epilogue form in the union table.)
    Diagnostic diagnostic2;
    CHECK(!age::engine::codegen::analyze_function(
        code_of({0x55, 0x8B, 0xEC, 0xF7, 0xF0, 0xC3}), 0x70007000u,
        &sentinel, &diagnostic2));
    CHECK(!diagnostic2.code.empty());
    CHECK(sentinel.function_ea == before.function_ea);
    CHECK(sentinel.normal_ranges == before.normal_ranges);
    CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
    CHECK(sentinel.facts.frame_accesses.size() ==
          before.facts.frame_accesses.size());
    CHECK(sentinel.cfg.insns.size() == before_insns);
}

FrameAccessFact fixed_access(guest_ea ea, FrameAccessKind kind,
                             std::int32_t disp, u8 width_bits) {
    FrameAccessFact fact;
    fact.source_ea = ea;
    fact.kind = kind;
    fact.base = Reg::EBP;
    fact.disp = disp;
    fact.has_index = false;
    fact.scale = 1;
    fact.width_bits = width_bits;
    fact.resolution = FrameAccessResolution::Fixed;
    fact.dynamic_address = false;
    fact.fail_closed = false;
    return fact;
}

void test_frame_access_bridge() {
    FunctionFacts facts;
    facts.frame_accesses.push_back(
        fixed_access(0x7000D000u, FrameAccessKind::Read, -4, 32));
    facts.frame_accesses.push_back(
        fixed_access(0x7000D003u, FrameAccessKind::Write, -5, 8));
    facts.frame_accesses.push_back(fixed_access(
        0x7000D006u, FrameAccessKind::ReadModifyWrite, -8, 32));
    facts.frame_accesses.push_back(fixed_access(
        0x7000D009u, FrameAccessKind::AddressFormed, -0x10, 32));
    FrameAccessFact capture =
        fixed_access(0x7000D00Cu, FrameAccessKind::EspCapture, -0x14, 32);
    capture.esp_value_known = true;
    capture.esp_value_disp = -0x14;
    facts.frame_accesses.push_back(capture);
    FrameAccessFact envelope;
    envelope.source_ea = 0x7000D00Fu;
    envelope.kind = FrameAccessKind::Read;
    envelope.base = Reg::EBP;
    envelope.disp = -0x114;
    envelope.has_index = true;
    envelope.index = Reg::ECX;
    envelope.scale = 4;
    envelope.width_bits = 32;
    envelope.resolution = FrameAccessResolution::ProvenEnvelope;
    envelope.dynamic_address = false;
    envelope.fail_closed = false;
    envelope.has_envelope = true;
    envelope.envelope_low_disp = -0x200;
    envelope.envelope_span_bytes = 0x100;
    facts.frame_accesses.push_back(envelope);

    std::vector<age::engine::threads::FrameAccessFact> out;
    std::vector<FrameAccessFact> unresolved;
    CHECK(frame_plan_accesses_from_facts(facts, &out, &unresolved));
    CHECK(out.size() == 6);
    CHECK(unresolved.empty());
    if (out.size() == 6) {
        CHECK(out[0].site_ea == 0x7000D000u);
        CHECK(out[0].low_disp == -4);
        CHECK(out[0].span_bytes == 4);
        CHECK(out[0].kind == age::engine::threads::FrameAccessKind::Read);
        CHECK(out[0].span_is_envelope == false);

        CHECK(out[1].site_ea == 0x7000D003u);
        CHECK(out[1].low_disp == -5);
        CHECK(out[1].span_bytes == 1);
        CHECK(out[1].kind == age::engine::threads::FrameAccessKind::Write);

        CHECK(out[2].kind ==
              age::engine::threads::FrameAccessKind::ReadModifyWrite);
        CHECK(out[3].kind ==
              age::engine::threads::FrameAccessKind::AddressFormed);
        CHECK(out[4].kind ==
              age::engine::threads::FrameAccessKind::EspCapture);
        CHECK(out[4].esp_value_known);
        CHECK(out[4].esp_value_disp == -0x14);

        CHECK(out[5].site_ea == 0x7000D00Fu);
        CHECK(out[5].low_disp == -0x200);
        CHECK(out[5].span_bytes == 0x100);
        CHECK(out[5].span_is_envelope);
        CHECK(out[5].kind == age::engine::threads::FrameAccessKind::Read);
    }

    // WinMain-shaped indexed 8-bit write without a proven envelope: it must
    // stay unresolved (never folded into a fixed slot), and Fixed facts still
    // convert into out while the bridge reports failure.
    FunctionFacts dynamic;
    dynamic.frame_accesses.push_back(
        fixed_access(0x7000E000u, FrameAccessKind::Read, -4, 32));
    FrameAccessFact indexed;
    indexed.source_ea = 0x7000E003u;
    indexed.kind = FrameAccessKind::Write;
    indexed.base = Reg::EBP;
    indexed.disp = -0x114;
    indexed.has_index = true;
    indexed.index = Reg::EBX;
    indexed.scale = 1;
    indexed.width_bits = 8;
    indexed.resolution = FrameAccessResolution::DynamicUnresolved;
    indexed.dynamic_address = true;
    indexed.fail_closed = true;
    dynamic.frame_accesses.push_back(indexed);
    FrameAccessFact esp_relative = fixed_access(
        0x7000E006u, FrameAccessKind::EspRelative, 0x10, 32);
    esp_relative.fail_closed = true;
    dynamic.frame_accesses.push_back(esp_relative);

    out.clear();
    unresolved.clear();
    CHECK(!frame_plan_accesses_from_facts(dynamic, &out, &unresolved));
    CHECK(out.size() == 1);
    if (out.size() == 1) {
        CHECK(out[0].site_ea == 0x7000E000u);
        CHECK(out[0].low_disp == -4);
    }
    CHECK(unresolved.size() == 2);
    if (unresolved.size() == 2) {
        CHECK(same_frame_access(unresolved[0], indexed));
        CHECK(unresolved[0].has_index);
        CHECK(unresolved[0].index == Reg::EBX);
        CHECK(unresolved[0].scale == 1);
        CHECK(unresolved[0].disp == -0x114);
        CHECK(unresolved[0].width_bits == 8);
        CHECK(unresolved[0].resolution ==
              FrameAccessResolution::DynamicUnresolved);
        CHECK(unresolved[0].dynamic_address);
        CHECK(unresolved[0].fail_closed);
        CHECK(unresolved[0].source_ea == 0x7000E003u);
        CHECK(same_frame_access(unresolved[1], esp_relative));
        CHECK(unresolved[1].kind == FrameAccessKind::EspRelative);
    }

    // A null unresolved pointer must not make the failure disappear.
    std::vector<age::engine::threads::FrameAccessFact> out_only;
    CHECK(!frame_plan_accesses_from_facts(dynamic, &out_only, nullptr));
    CHECK(out_only.size() == 1);
    // A null out pointer is allowed; the unresolved list is still returned.
    std::vector<FrameAccessFact> unresolved_only;
    CHECK(!frame_plan_accesses_from_facts(dynamic, nullptr, &unresolved_only));
    CHECK(unresolved_only.size() == 2);
}

}  // namespace

// A noreturn-path body save is omitted from the interface facts; the normal
// path keeps its own explicit writes (including a callee-saved GPR), and the
// projected facts still infer the generic I32/EAX ABI.
void test_noreturn_body_save_projection() {
    // B.1 Body save only on the terminal-call path.
    {
        constexpr guest_ea kEa = 0x700A2000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x85,
                     0xC0, 0x74, 0x02, 0x5D, 0xC3, 0x57, 0x90, 0xE8, 0x00,
                     0x00, 0x00, 0x00}),
            kEa, &analysis, &diagnostic));
        CHECK(diagnostic.code.empty());
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.saved_restored.empty());
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));

        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.saved_restored.empty());
        CHECK(projected.exit_writes == RegSet::of(Reg::EAX));

        GuestAbi abi;
        Diagnostic inference_diagnostic;
        CHECK(age::engine::abi::infer_generic_abi_from_facts(
            projected, kEa, age::engine::abi::EcxRole::NotAParameter, &abi,
            &inference_diagnostic));
        CHECK(abi.writes == RegSet::of(Reg::EAX));
        CHECK(abi.params.empty());
        CHECK(abi.ret.kind == RetKind::I32);
        CHECK(abi.ret.regs == RegSet::of(Reg::EAX));
        CHECK(abi.cleanup.owner == CleanupOwner::Caller);
    }
    // B.2 Normal path explicitly writes EDI while the noreturn path saves
    // EDI: the save is omitted from saved_restored, but EDI stays a real
    // callee clobber in exit_writes and the inferred ABI writes.
    {
        constexpr guest_ea kEa = 0x700A2100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xBF, 0x01, 0x00, 0x00, 0x00, 0xB8,
                     0x01, 0x00, 0x00, 0x00, 0x85, 0xC0, 0x74, 0x02, 0x5D,
                     0xC3, 0x57, 0x90, 0xE8, 0x00, 0x00, 0x00, 0x00}),
            kEa, &analysis, &diagnostic));
        CHECK(diagnostic.code.empty());
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.saved_restored.empty());
        CHECK(facts.exit_writes.contains(Reg::EDI));
        CHECK(facts.exit_writes.contains(Reg::EAX));
        CHECK(facts.return_defs.contains(Reg::EDI));
        CHECK(facts.return_defs.contains(Reg::EAX));

        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.saved_restored.empty());
        CHECK(projected.exit_writes.contains(Reg::EDI));
        CHECK(projected.exit_writes.contains(Reg::EAX));

        GuestAbi abi;
        Diagnostic inference_diagnostic;
        CHECK(age::engine::abi::infer_generic_abi_from_facts(
            projected, kEa, age::engine::abi::EcxRole::NotAParameter, &abi,
            &inference_diagnostic));
        CHECK(abi.writes.contains(Reg::EDI));
        CHECK(abi.writes.contains(Reg::EAX));
    }
}

void test_mul_setcc_stosd_projection() {
    {
        // push ebp; mov ebp,esp; mov eax,1; mov edx,2; mul edx; seto cl;
        // pop ebp; ret
        constexpr guest_ea kEa = 0x70006100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA,
                     0x02, 0x00, 0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90, 0xC1, 0x5D,
                     0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK((facts.flags_read & age::engine::codegen::kFlagOf) != 0);
        CHECK(facts.flags_written ==
              (age::engine::codegen::kFlagCf | age::engine::codegen::kFlagOf));
        CHECK((facts.flags_undefined &
               (age::engine::codegen::kFlagZf |
                age::engine::codegen::kFlagSf)) ==
              (age::engine::codegen::kFlagZf |
               age::engine::codegen::kFlagSf));
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.flags_read == facts.flags_read);
        CHECK(projected.flags_written == facts.flags_written);
        CHECK(projected.entry_live_in == facts.entry_live_in);
        CHECK(projected.exit_writes == facts.exit_writes);
        CHECK(projected.memory_reads == facts.memory_reads);
        CHECK(projected.memory_writes == facts.memory_writes);
    }
    {
        // push ebp; mov ebp,esp; mov ecx,4; mov edi,0x100; rep stosd;
        // pop ebp; ret
        constexpr guest_ea kEa = 0x70006200u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xB9, 0x04, 0x00, 0x00, 0x00, 0xBF,
                     0x00, 0x01, 0x00, 0x00, 0xF3, 0xAB, 0x5D, 0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == 0);
        CHECK(facts.memory_reads.empty());
        CHECK(facts.memory_writes.size() == 1);
        if (facts.memory_writes.size() == 1) {
            const MemoryWrite& write = facts.memory_writes[0];
            CHECK(write.ea == kEa + 13u);
            CHECK(write.base == Reg::EDI);
            CHECK(!write.has_index);
            CHECK(write.width_bits == 32);
            CHECK(write.disp == 0);
        }
        CHECK(facts.exit_writes ==
              RegSet::of(Reg::ECX).with(Reg::EDI));
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.memory_writes == facts.memory_writes);
        CHECK(projected.memory_reads == facts.memory_reads);
        CHECK(projected.exit_writes == facts.exit_writes);
        CHECK(projected.flags_read == 0);
        CHECK(projected.flags_written == 0);
    }
}

void test_cdq_idiv_projection() {
    {
        // push ebp; mov ebp,esp; mov eax,1; cdq; idiv ecx; pop ebp; ret
        // ECX is read before it is defined (entry live-in); cdq defines EDX.
        constexpr guest_ea kEa = 0x70006300u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x99,
                     0xF7, 0xF9, 0x5D, 0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == 0);
        CHECK(facts.flags_undefined == age::engine::codegen::kArithmeticFlags);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(!facts.entry_live_in.contains(Reg::EDX));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX).with(Reg::EDX));
        CHECK(facts.memory_reads.empty());
        CHECK(facts.memory_writes.empty());
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.flags_read == facts.flags_read);
        CHECK(projected.flags_written == facts.flags_written);
        CHECK(projected.entry_live_in == facts.entry_live_in);
        CHECK(projected.exit_writes == facts.exit_writes);
        CHECK(projected.memory_reads == facts.memory_reads);
        CHECK(projected.memory_writes == facts.memory_writes);
    }
    {
        // push ebp; mov ebp,esp; mov eax,1; mov ecx,2; cdq; idiv ecx;
        // pop ebp; ret. ECX is written before idiv, so no entry live-in and
        // ECX joins the exit writes.
        constexpr guest_ea kEa = 0x70006400u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xB9,
                     0x02, 0x00, 0x00, 0x00, 0x99, 0xF7, 0xF9, 0x5D, 0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == 0);
        CHECK(facts.flags_undefined == age::engine::codegen::kArithmeticFlags);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(facts.memory_reads.empty());
        CHECK(facts.memory_writes.empty());
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.flags_read == facts.flags_read);
        CHECK(projected.flags_written == facts.flags_written);
        CHECK(projected.entry_live_in == facts.entry_live_in);
        CHECK(projected.exit_writes == facts.exit_writes);
        CHECK(projected.memory_reads == facts.memory_reads);
        CHECK(projected.memory_writes == facts.memory_writes);
    }
}

void test_rol_projection() {
    {
        // push ebp; mov ebp,esp; mov eax,ecx; rol eax,0Bh; pop ebp; ret
        // ECX is read before it is defined (entry live-in); ROL is an EAX
        // read-modify-write and defines CF while leaving OF undefined.
        constexpr guest_ea kEa = 0x70006500u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0xC1, 0xC0, 0x0B, 0x5D,
                     0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == age::engine::codegen::kFlagCf);
        CHECK(facts.flags_undefined == age::engine::codegen::kFlagOf);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(facts.memory_reads.empty());
        CHECK(facts.memory_writes.empty());
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.flags_read == facts.flags_read);
        CHECK(projected.flags_written == facts.flags_written);
        CHECK(projected.entry_live_in == facts.entry_live_in);
        CHECK(projected.exit_writes == facts.exit_writes);
        CHECK(projected.memory_reads == facts.memory_reads);
        CHECK(projected.memory_writes == facts.memory_writes);
    }
    {
        // rol eax,1 defines both CF and OF.
        constexpr guest_ea kEa = 0x70006600u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0xC1, 0xC0, 0x01, 0x5D,
                     0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written ==
              (age::engine::codegen::kFlagCf | age::engine::codegen::kFlagOf));
        CHECK(facts.flags_undefined == 0);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.flags_written == facts.flags_written);
        CHECK(projected.entry_live_in == facts.entry_live_in);
        CHECK(projected.exit_writes == facts.exit_writes);
    }
    {
        // rol eax,0x20 masks the count to zero: flags are untouched while the
        // EAX read-modify-write and ABI facts stay the same.
        constexpr guest_ea kEa = 0x70006700u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0xC1, 0xC0, 0x20, 0x5D,
                     0xC3}),
            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == 0);
        CHECK(facts.flags_undefined == 0);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.flags_read == 0);
        CHECK(projected.flags_written == 0);
        CHECK(projected.entry_live_in == facts.entry_live_in);
        CHECK(projected.exit_writes == facts.exit_writes);
    }
}

// Restricted frameless facts project unchanged: saved_restored, call_sites,
// entry_live_in, stack_base_model/frame_unknown are carried verbatim (no new
// projection fields are needed).
void test_frameless_save_projection() {
    constexpr guest_ea kEa = 0x70006000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(age::engine::codegen::analyze_function(
        code_of({0x56, 0x57,                    // push esi; push edi
                 0x8B, 0xF9,                    // mov edi,ecx
                 0x8D, 0x77, 0x10,             // lea esi,[edi+10h]
                 0x56, 0x6A, 0x04,             // push esi; push 4
                 0xE8, 0x00, 0x00, 0x00, 0x00, // call next (opaque direct)
                 0x83, 0xC4, 0x08,             // add esp,8
                 0x5F, 0x5E,                   // pop edi; pop esi
                 0xC3}),                       // ret
        kEa, &analysis, &diagnostic));
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.stack_base_model == StackBaseModel::NoStackAccess);
    CHECK(!facts.frame_unknown);
    CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(facts.saved_restored.size() == 2);
    CHECK(facts.call_sites.size() == 1);
    const AbiFacts projected = abi_facts_from_analysis(analysis);
    CHECK(projected.stack_base_model == facts.stack_base_model);
    CHECK(projected.frame_unknown == facts.frame_unknown);
    CHECK(projected.entry_live_in == facts.entry_live_in);
    CHECK(projected.saved_restored == facts.saved_restored);
    CHECK(same_call_sites(projected.call_sites, facts.call_sites));
    CHECK(projected.call_sites.size() == 1);
    if (projected.call_sites.size() == 1) {
        CHECK(projected.call_sites[0].args.size() == 2);
        CHECK(projected.call_sites[0].has_cleanup);
        CHECK(projected.call_sites[0].cleanup_bytes == 8u);
    }
    CHECK(!projected.eh_region.has_eh_frame_prologue);
}

int main() {
    test_projection_field_by_field();
    test_shared_analyzer_canonical_facts();
    test_shared_call_sites_projection();
    test_synthetic_eh_projection_and_inference();
    test_eh_push_cookie_projection();
    test_leave_epilogue_projection();
    test_hotpatch_entry_projection();
    test_failure_atomicity_and_window_contract();
    test_frame_access_bridge();
    test_noreturn_body_save_projection();
    test_mul_setcc_stosd_projection();
    test_cdq_idiv_projection();
    test_rol_projection();
    test_frameless_save_projection();

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "facts_projection_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "facts_projection_probe: OK (%d checks; canonical facts/projection, "
        "identity/windows, shared analyzer facts, frame-access bridge)\n",
        g_checks);
    return 0;
}
