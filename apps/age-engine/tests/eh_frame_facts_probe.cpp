// Module 03 R2 S4 probe: EH-frame and standard EBP facts through the single
// unified analyze_function + abi_facts_from_analysis projection (the legacy
// EH-frame adapter and its AbiFactsScope are deleted).
//
// Synthetic byte fixtures only for the unconditional pure tier. The optional
// real-AGE branch (argv[1]) reads the asset read-only, recovers WinMain's
// normal ranges with 03 recover_function_extent, and checks the ABI facts /
// 02 generic inference. EAs in the real branch are probe identity locators
// only; no fixed range count/length, normal-ret EA or handler EA is pinned.
// The production analyzer never sees these fixture/test EAs as rules.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/frame_access_bridge.h"
#include "codegen/function_extent.h"
#include "codegen/validator.h"
#include "loader/pe_image.h"

namespace {

namespace abi = age::engine::abi;
namespace codegen = age::engine::codegen;
namespace loader = age::engine::loader;
using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using abi::AbiClass;
using abi::ArgAreaMode;
using abi::CleanupOwner;
using abi::CodeRange;
using abi::RangeRole;
using abi::Reg;
using abi::RegSet;
using abi::RetKind;
using codegen::AbiFacts;
using codegen::AbiFactsScope;
using codegen::BranchFact;
using codegen::CallSiteFact;
using codegen::CallTargetKind;
using codegen::CfgBlockFact;
using codegen::Cond;
using codegen::Gpr32;
using codegen::EhFactsExclusion;
using codegen::EhFactsExclusionKind;
using codegen::EhFramePrologueFacts;
using codegen::FrameLocalAlias;
using codegen::MemoryRead;
using codegen::MemoryWrite;
using codegen::NormalReturn;
using codegen::ReturnOutputFact;
using codegen::ReturnSourceKind;
using codegen::SavedRestored;
using codegen::StackArgRead;
using codegen::StackBaseModel;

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

// ---------------------------------------------------------------------------
// Small x86-32 byte emitter and synthetic fixtures.
// ---------------------------------------------------------------------------

constexpr guest_ea kEntry = 0x70001000u;
constexpr guest_ea kCallTarget = 0x70002000u;
constexpr guest_ea kAbsWriteAddress = 0x70003000u;
constexpr u32 kGcCookieAddress = 0x00559A68u;
constexpr u32 kHandlerImm = 0x00519902u;

struct Asm {
    explicit Asm(guest_ea base) : base(base) {}

    guest_ea ea() const {
        return static_cast<guest_ea>(base +
                                     static_cast<guest_ea>(code.size()));
    }

    void emit(std::initializer_list<u8> bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    }

    void emit(const std::vector<u8>& bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    }

    void le32(u32 value) {
        code.push_back(static_cast<u8>(value & 0xFFu));
        code.push_back(static_cast<u8>((value >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((value >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    }

    void call_rel32(guest_ea target) {
        const guest_ea at = ea();
        emit({0xE8});
        le32(static_cast<u32>(target - (at + 5)));
    }

    guest_ea base = 0;
    std::vector<u8> code;
};

// Single epilogue bytes used by both the single-return and multi-return
// fixtures. `skip_pop_edi` deliberately leaves one prologue save item on the
// save stack (N5a).
std::vector<u8> epilogue_bytes(bool xor_eax, bool skip_pop_edi) {
    std::vector<u8> bytes;
    auto add = [&](std::initializer_list<u8> item) {
        bytes.insert(bytes.end(), item.begin(), item.end());
    };
    add({0x8B, 0x4D, 0xF4});              // mov ecx,[ebp-0xC]
    add({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    add({0x59});                           // pop ecx (matches Temp(EAX))
    if (!skip_pop_edi) {
        add({0x5F});                       // pop edi
    }
    add({0x5E});                           // pop esi
    add({0x5B});                           // pop ebx
    if (xor_eax) {
        add({0x33, 0xC0});                 // xor eax,eax
    }
    add({0x8B, 0xE5});                     // mov esp,ebp
    add({0x5D});                           // pop ebp
    add({0xC2, 0x10, 0x00});               // ret 0x10
    return bytes;
}

struct FixtureOptions {
    bool call_only_eax = false;
    bool save_not_restored = false;
    bool branch_to_gap = false;
    bool multi_return = false;
};

struct Fixture {
    std::vector<u8> code;
    guest_ea entry = kEntry;
    guest_ea handler_begin = 0;
    guest_ea handler_end = 0;
    guest_ea end = 0;
    guest_ea push_minus_one_ea = 0;
    guest_ea push_handler_ea = 0;
    guest_ea fs0_read_ea = 0;
    guest_ea fs0_push_ea = 0;
    guest_ea node_lea_ea = 0;
    guest_ea fs0_write_ea = 0;
    guest_ea esp_capture_ea = 0;
    guest_ea gs_abs_read_ea = 0;
    guest_ea abs_write_ea = 0;
    guest_ea direct_call_ea = 0;
    guest_ea indirect_call_ea = 0;
    guest_ea jmp_ea = 0;
    guest_ea xor_eax_ea = 0;
    guest_ea mov_esp_ebp_ea = 0;
    std::vector<guest_ea> ret_eas;
};

Fixture make_fixture(const FixtureOptions& options) {
    Fixture f;
    Asm a(kEntry);
    a.emit({0x55});                     // push ebp
    a.emit({0x8B, 0xEC});               // mov ebp,esp
    f.push_minus_one_ea = a.ea();
    a.emit({0x6A, 0xFF});               // push -1
    f.push_handler_ea = a.ea();
    a.emit({0x68});
    a.le32(kHandlerImm);                // push handler-like imm32
    f.fs0_read_ea = a.ea();
    a.emit({0x64, 0xA1, 0, 0, 0, 0});   // mov eax,fs:[0]
    f.fs0_push_ea = a.ea();
    a.emit({0x50});                     // push eax (old fs0)
    a.emit({0x81, 0xEC, 0xC4, 0x03, 0x00, 0x00});  // sub esp,0x3C4
    f.gs_abs_read_ea = a.ea();
    a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});        // mov eax,[gs cookie]
    a.emit({0x33, 0xC5});                          // xor eax,ebp
    a.emit({0x89, 0x45, 0xEC});                    // mov [ebp-0x14],eax
    a.emit({0x53});                     // push ebx
    a.emit({0x56});                     // push esi
    a.emit({0x57});                     // push edi
    a.emit({0x50});                     // push eax (temp)
    f.node_lea_ea = a.ea();
    a.emit({0x8D, 0x45, 0xF4});         // lea eax,[ebp-0xC]
    f.fs0_write_ea = a.ea();
    a.emit({0x64, 0xA3, 0, 0, 0, 0});   // mov fs:[0],eax
    f.esp_capture_ea = a.ea();
    a.emit({0x89, 0x65, 0xF0});         // mov [ebp-0x10],esp
    if (!options.call_only_eax) {
        a.emit({0x8B, 0x75, 0x08});     // mov esi,[ebp+8]
        a.emit({0x8B, 0x7D, 0x10});     // mov edi,[ebp+0x10]
        a.emit({0x8B, 0x45, 0x14});     // mov eax,[ebp+0x14]
    } else {
        a.emit({0x8B, 0x5D, 0x08});     // mov ebx,[ebp+8]
        a.emit({0x8B, 0x75, 0x10});     // mov esi,[ebp+0x10]
        a.emit({0x8B, 0x55, 0x14});     // mov edx,[ebp+0x14]
    }
    f.abs_write_ea = a.ea();
    a.emit({0xA3, 0x00, 0x30, 0x00, 0x70});  // mov [0x70003000],eax
    f.direct_call_ea = a.ea();
    a.call_rel32(kCallTarget);          // opaque direct call (target outside hull)
    f.indirect_call_ea = a.ea();
    a.emit({0xFF, 0xD0});               // opaque call eax
    a.emit({0xC6, 0x45, 0xFC, 0x00});   // mov byte [ebp-4],0 (local/state)
    f.jmp_ea = a.ea();
    if (options.branch_to_gap) {
        a.emit({0xEB, 0x00});           // jmp into handler gap
    } else {
        a.emit({0xEB, 0x06});           // jmp over handler (6-byte handler)
    }
    f.handler_begin = a.ea();
    a.emit({0xB8, 0x7C, 0xB5, 0x4B, 0x00});  // mov eax,imm32 (handler)
    a.emit({0xC3});                          // ret (handler ret, in gap)
    f.handler_end = a.ea();
    if (options.multi_return) {
        const std::vector<u8> epilogue = epilogue_bytes(true, false);
        a.emit({0x85, 0xC0});  // test eax,eax
        a.emit({0x75, static_cast<u8>(epilogue.size())});  // jne alt
        const guest_ea ep1 = a.ea();
        a.emit(epilogue);
        const guest_ea ret1 = static_cast<guest_ea>(a.ea() - 3);
        const guest_ea ep2 = a.ea();
        a.emit(epilogue);
        const guest_ea ret2 = static_cast<guest_ea>(a.ea() - 3);
        f.ret_eas = {ret1, ret2};
        (void)ep1;
        (void)ep2;
        f.end = a.ea();
    } else {
        const guest_ea ep_start = a.ea();
        const std::vector<u8> epilogue =
            epilogue_bytes(!options.call_only_eax,
                           options.save_not_restored);
        a.emit(epilogue);
        f.end = a.ea();
        const guest_ea ret_ea = static_cast<guest_ea>(f.end - 3);
        f.ret_eas = {ret_ea};
        // mov esp,ebp (2 bytes) + pop ebp (1 byte) precede the ret start.
        f.mov_esp_ebp_ea = static_cast<guest_ea>(ret_ea - 3);
        if (!options.call_only_eax) {
            // ep offset of xor eax,eax: 3 (mov ecx) + 7 (mov fs) + 1 (pop ecx)
            // + 1 (pop edi) + 1 (pop esi) + 1 (pop ebx) = 14.
            f.xor_eax_ea = static_cast<guest_ea>(ep_start + 14);
        }
    }
    f.code = std::move(a.code);
    return f;
}

std::vector<CodeRange> normal_windows(const Fixture& f) {
    return {CodeRange{f.entry, f.handler_begin, 0, RangeRole::NormalBody},
            CodeRange{f.handler_end, f.end, 0, RangeRole::NormalBody}};
}

// ---------------------------------------------------------------------------
// Minimal standard EH-frame fixture (no saves/temp; setup/GS registers are
// parameters) used by the 16-bit test and loop cases.
// ---------------------------------------------------------------------------

void emit_minimal_eh_prologue(Asm& a, u8 setup_reg, u8 gs_reg) {
    a.emit({0x55});                                 // push ebp
    a.emit({0x8B, 0xEC});                           // mov ebp,esp
    a.emit({0x6A, 0xFF});                           // push -1
    a.emit({0x68});
    a.le32(kHandlerImm);                            // push handler-like imm
    a.emit({0x64, 0x8B,
            static_cast<u8>(0x05u | ((setup_reg & 7u) << 3)), 0, 0, 0, 0});
    a.emit({static_cast<u8>(0x50u + (setup_reg & 7u))});  // push r
    a.emit({0x83, 0xEC, 0x10});                     // sub esp,0x10
    a.emit({0x8B,
            static_cast<u8>(0x05u | ((gs_reg & 7u) << 3))});
    a.le32(kGcCookieAddress);                       // mov gs,[cookie]
    a.emit({0x33,
            static_cast<u8>(0xC5u | ((gs_reg & 7u) << 3))});  // xor gs,ebp
    a.emit({0x89, static_cast<u8>(0x45u | ((gs_reg & 7u) << 3)),
            0xEC});                                 // mov [ebp-0x14],gs
    a.emit({0x8D, static_cast<u8>(0x45u | ((setup_reg & 7u) << 3)),
            0xF4});                                 // lea r,[ebp-0xC]
    a.emit({0x64, 0x89,
            static_cast<u8>(0x05u | ((setup_reg & 7u) << 3)), 0, 0, 0, 0});
}

struct MiniFixture {
    std::vector<u8> code;
    guest_ea entry = kEntry;
    guest_ea body_begin = 0;
    guest_ea test_ea = 0;
    guest_ea mov_al_ea = 0;
    guest_ea mov_ah_ea = 0;
    guest_ea loop_start = 0;
    guest_ea jl_ea = 0;
    guest_ea jmp_ea = 0;
    guest_ea ret_ea = 0;
    guest_ea end = 0;
};

MiniFixture make_mini_fixture(const std::vector<u8>& body, u8 setup_reg,
                              u8 gs_reg) {
    MiniFixture f;
    Asm a(kEntry);
    emit_minimal_eh_prologue(a, setup_reg, gs_reg);
    f.body_begin = a.ea();
    a.emit(body);
    // Epilogue: restore the EH node, mov esp,ebp; pop ebp; ret (no save/temp
    // items exist in this minimal frame).
    a.emit({0x8B, 0x4D, 0xF4});                      // mov ecx,[ebp-0xC]
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});          // mov fs:[0],ecx
    a.emit({0x8B, 0xE5});                            // mov esp,ebp
    a.emit({0x5D});                                  // pop ebp
    f.ret_ea = a.ea();
    a.emit({0xC3});                                  // ret
    f.end = a.ea();
    f.code = std::move(a.code);
    return f;
}

Fixture mini_as_fixture(const MiniFixture& mini) {
    Fixture f;
    f.code = mini.code;
    f.entry = mini.entry;
    return f;
}

std::vector<CodeRange> whole_window(guest_ea entry, guest_ea end) {
    return {CodeRange{entry, end, 0, RangeRole::NormalBody}};
}

bool ea_in_windows(guest_ea ea, const std::vector<CodeRange>& windows) {
    for (const CodeRange& range : windows) {
        if (range.begin <= ea && ea < range.end) {
            return true;
        }
    }
    return false;
}

std::span<const u8> bytes_span(const std::vector<u8>& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

codegen::FunctionAnalysisOptions make_options(
    const std::vector<CodeRange>& normals,
    const std::vector<EhFactsExclusion>& exclusions) {
    codegen::FunctionAnalysisOptions options;
    options.normal_ranges =
        std::span<const CodeRange>(normals.data(), normals.size());
    options.non_normal_ranges =
        std::span<const EhFactsExclusion>(exclusions.data(), exclusions.size());
    return options;
}

// ---------------------------------------------------------------------------
// Sentinel facts / diagnostics and success/failure helpers.
// ---------------------------------------------------------------------------

AbiFacts sentinel_facts() {
    AbiFacts facts;
    facts.scope = AbiFactsScope::UnifiedFunction;
    facts.entry_live_in = RegSet::of(Reg::ECX);
    facts.exit_writes = RegSet::of(Reg::EDX);
    NormalReturn normal_return;
    normal_return.ea = 0xDEADBEEFu;
    normal_return.ret_imm_bytes = 7;
    normal_return.tail_jump = true;
    facts.normal_returns.push_back(normal_return);
    CallSiteFact call;
    call.ea = 0xBEEFCAFEu;
    call.kind = CallTargetKind::Memory;
    call.target_disp = 0x1234;
    call.caller_saved_writes = RegSet::of(Reg::EAX);
    facts.call_sites.push_back(call);
    facts.eh_region.has_eh_frame_prologue = true;
    facts.eh_region.prologue.handler_push_imm = 0xCAFEu;
    return facts;
}

bool is_sentinel(const AbiFacts& facts) {
    return facts.scope == AbiFactsScope::UnifiedFunction &&
           facts.entry_live_in == RegSet::of(Reg::ECX) &&
           facts.exit_writes == RegSet::of(Reg::EDX) &&
           facts.normal_returns.size() == 1 &&
           facts.normal_returns[0].ea == 0xDEADBEEFu &&
           facts.normal_returns[0].ret_imm_bytes == 7 &&
           facts.normal_returns[0].tail_jump &&
           facts.call_sites.size() == 1 &&
           facts.call_sites[0].ea == 0xBEEFCAFEu &&
           facts.call_sites[0].kind == CallTargetKind::Memory &&
           facts.call_sites[0].target_disp == 0x1234 &&
           facts.call_sites[0].caller_saved_writes ==
               RegSet::of(Reg::EAX) &&
           facts.eh_region.has_eh_frame_prologue &&
           facts.eh_region.prologue.handler_push_imm == 0xCAFEu;
}

bool analyze_fixture(const Fixture& f,
                     const std::vector<CodeRange>& normals,
                     const std::vector<EhFactsExclusion>& exclusions,
                     AbiFacts* out, Diagnostic* diagnostic) {
    const codegen::FunctionAnalysisOptions options =
        make_options(normals, exclusions);
    codegen::FunctionAnalysis analysis;
    if (!codegen::analyze_function(bytes_span(f.code), f.entry, options,
                                   &analysis, diagnostic)) {
        return false;  // failure: *out stays untouched (atomicity)
    }
    *out = codegen::abi_facts_from_analysis(analysis);
    return true;
}

bool analyze_raw(const std::vector<u8>& code, guest_ea entry,
                 const std::vector<CodeRange>& normals,
                 const std::vector<EhFactsExclusion>& exclusions,
                 AbiFacts* out, Diagnostic* diagnostic) {
    const codegen::FunctionAnalysisOptions options =
        make_options(normals, exclusions);
    codegen::FunctionAnalysis analysis;
    if (!codegen::analyze_function(bytes_span(code), entry, options, &analysis,
                                   diagnostic)) {
        return false;  // failure: *out stays untouched (atomicity)
    }
    *out = codegen::abi_facts_from_analysis(analysis);
    return true;
}

bool expect_success(const char* label, const Fixture& f,
                    const std::vector<CodeRange>& normals,
                    const std::vector<EhFactsExclusion>& exclusions,
                    AbiFacts* out) {
    *out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "sentinel";
    diagnostic.code = "sentinel";
    const bool ok = analyze_fixture(f, normals, exclusions, out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected success, got code=%s form=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    CHECK(diagnostic.phase == "sentinel");
    CHECK(diagnostic.code == "sentinel");
    return true;
}

void expect_failure(const char* label, const Fixture& f,
                    const std::vector<CodeRange>& normals,
                    const std::vector<EhFactsExclusion>& exclusions,
                    const char* expected_code, const char* expected_form,
                    std::optional<guest_ea> expected_insn_ea) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "pre";
    diagnostic.code = "pre";
    const bool ok = analyze_fixture(f, normals, exclusions, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected failure, got success\n",
                     label);
        ++g_failures;
        return;
    }
    CHECK(is_sentinel(out));
    CHECK(diagnostic.phase == "analyze");
    ++g_checks;
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected code %s, got %s (form=%s reason=%s)\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    ++g_checks;
    if (!diagnostic.form.has_value()) {
        std::fprintf(stderr, "FAIL %s: missing form (expected %s)\n", label,
                     expected_form);
        ++g_failures;
    } else if (*diagnostic.form != expected_form) {
        std::fprintf(stderr,
                     "FAIL %s: expected form %s, got %s (code=%s reason=%s)\n",
                     label, expected_form, diagnostic.form->c_str(),
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
    }
    if (expected_insn_ea.has_value()) {
        ++g_checks;
        if (!diagnostic.insn_ea.has_value() ||
            *diagnostic.insn_ea != *expected_insn_ea) {
            std::fprintf(stderr,
                         "FAIL %s: expected insn_ea 0x%08X, got %s\n", label,
                         static_cast<unsigned>(*expected_insn_ea),
                         diagnostic.insn_ea.has_value()
                             ? ("0x" + std::to_string(
                                            static_cast<unsigned>(
                                                *diagnostic.insn_ea)))
                                   .c_str()
                             : "<none>");
            ++g_failures;
        }
    }
}

// ---------------------------------------------------------------------------
// 02 generic inference mapping (test-local; 02 is not modified).
// ---------------------------------------------------------------------------

abi::AbiEvidence evidence_from_facts(const AbiFacts& facts) {
    abi::AbiEvidence evidence;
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

bool infer_from_facts(const AbiFacts& facts, abi::GuestAbi* out,
                      abi::AbiInferenceError* error) {
    const abi::AbiEvidence evidence = evidence_from_facts(facts);
    const abi::AbiInferencePolicy policy =
        abi::make_shared_cfg_abi_policy(abi::EcxRole::NotAParameter);
    return abi::infer_guest_abi(evidence, policy, out, error);
}

void check_expected_abi(const AbiFacts& facts, std::size_t normal_ret_count) {
    abi::GuestAbi out;
    out.id = 0xDEADBEEFu;
    abi::AbiInferenceError error;
    const bool ok = infer_from_facts(facts, &out, &error);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL infer_guest_abi: form=%s reason=%s\n",
                     error.form.c_str(), error.reason.c_str());
        return;
    }
    CHECK(out.arg_area_mode == ArgAreaMode::Direct);
    CHECK(out.this_unused);
    CHECK(out.this_loc.kind == abi::Location::Kind::None);
    CHECK(out.params_count == 3);
    CHECK(out.params.size() == 3);
    if (out.params.size() == 3) {
        const u16 expected_offsets[3] = {0, 8, 12};
        for (std::size_t i = 0; i < 3; ++i) {
            const abi::GuestParam& param = out.params[i];
            CHECK(param.index == static_cast<u16>(i));
            CHECK(param.cls == AbiClass::I32);
            CHECK(param.size == 4);
            CHECK(!param.is_this);
            CHECK(param.loc.kind == abi::Location::Kind::Stack);
            CHECK(param.loc.stack_off == expected_offsets[i]);
            CHECK(param.loc.size == 4);
        }
    }
    CHECK(out.ret.kind == RetKind::I32);
    CHECK(out.ret.value_cls == AbiClass::I32);
    CHECK(out.ret.regs == RegSet::of(Reg::EAX));
    CHECK(out.ret.width_bits == 32);
    CHECK(out.cleanup.owner == CleanupOwner::Callee);
    CHECK(out.cleanup.ret_imm_bytes == 16);
    CHECK(out.cleanup.unique_ret);
    CHECK(out.cleanup.normal_ret_count == normal_ret_count);
    CHECK(out.writes == facts.exit_writes);
}

// ---------------------------------------------------------------------------
// Core ABI-facts equality across normal-window and nonnormal-only inputs.
// ---------------------------------------------------------------------------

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

bool same_call_sites(const std::vector<CallSiteFact>& a,
                     const std::vector<CallSiteFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].ea != b[i].ea || a[i].kind != b[i].kind ||
            a[i].target_ea != b[i].target_ea ||
            a[i].target_reg != b[i].target_reg ||
            a[i].target_has_base != b[i].target_has_base ||
            a[i].target_base != b[i].target_base ||
            a[i].target_has_index != b[i].target_has_index ||
            a[i].target_index != b[i].target_index ||
            a[i].target_scale != b[i].target_scale ||
            a[i].target_disp != b[i].target_disp ||
            !(a[i].caller_saved_writes == b[i].caller_saved_writes)) {
            return false;
        }
    }
    return true;
}

bool same_aliases(const std::vector<FrameLocalAlias>& a,
                  const std::vector<FrameLocalAlias>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].ebp_disp != b[i].ebp_disp ||
            a[i].has_index != b[i].has_index || a[i].index != b[i].index ||
            a[i].scale != b[i].scale || a[i].stack_arg != b[i].stack_arg ||
            a[i].lea_eas != b[i].lea_eas) {
            return false;
        }
    }
    return true;
}

bool same_return_outputs(const std::vector<ReturnOutputFact>& a,
                         const std::vector<ReturnOutputFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].ret_ea != b[i].ret_ea || a[i].reg != b[i].reg ||
            a[i].source != b[i].source ||
            a[i].source_ea != b[i].source_ea ||
            a[i].fully_defined != b[i].fully_defined) {
            return false;
        }
    }
    return true;
}

bool same_core_abi_facts(const AbiFacts& a, const AbiFacts& b) {
    return a.scope == b.scope && a.stack_base_model == b.stack_base_model &&
           a.frame_unknown == b.frame_unknown &&
           a.entry_live_in == b.entry_live_in &&
           a.exit_writes == b.exit_writes &&
           a.normal_returns == b.normal_returns &&
           a.stack_arg_reads == b.stack_arg_reads &&
           a.arg_address_taken == b.arg_address_taken &&
           a.saved_restored == b.saved_restored &&
           a.memory_reads == b.memory_reads &&
           a.memory_writes == b.memory_writes &&
           a.cfg_blocks == b.cfg_blocks && a.branches == b.branches &&
           a.flags_read == b.flags_read &&
           a.flags_written == b.flags_written &&
           same_call_sites(a.call_sites, b.call_sites) &&
           same_aliases(a.frame_local_aliases, b.frame_local_aliases) &&
           same_return_outputs(a.return_outputs, b.return_outputs) &&
           a.eh_region.has_eh_frame_prologue ==
               b.eh_region.has_eh_frame_prologue &&
           same_prologue(a.eh_region.prologue, b.eh_region.prologue);
}

const ReturnOutputFact* find_return_output(const AbiFacts& facts,
                                           guest_ea ret_ea, Reg reg) {
    for (const ReturnOutputFact& output : facts.return_outputs) {
        if (output.ret_ea == ret_ea && output.reg == reg) {
            return &output;
        }
    }
    return nullptr;
}

void check_stack_arg_slots(const AbiFacts& facts) {
    CHECK(facts.stack_arg_reads.size() == 3);
    std::vector<u32> disps;
    for (const StackArgRead& read : facts.stack_arg_reads) {
        CHECK(read.width_bits == 32);
        CHECK(!read.written_before_read);
        CHECK(read.ebp_relative);
        CHECK(read.address == 0);
        CHECK(!read.byval_copy);
        CHECK(!read.object_field);
        disps.push_back(read.ebp_disp);
        CHECK(read.ebp_disp != 0x0Cu);
    }
    std::sort(disps.begin(), disps.end());
    CHECK((disps == std::vector<u32>{8, 0x10, 0x14}));
}

void check_saved_registers(const AbiFacts& facts) {
    RegSet saved;
    for (const SavedRestored& item : facts.saved_restored) {
        saved.add(item.reg);
        CHECK(!item.restore_eas.empty());
    }
    CHECK(saved == RegSet::of(Reg::EBX).with(Reg::ESI).with(Reg::EDI));
}

// ---------------------------------------------------------------------------
// Synthetic positive P1 and negatives.
// ---------------------------------------------------------------------------

void case_p1_standard() {
    const FixtureOptions options;
    const Fixture f = make_fixture(options);
    const std::vector<CodeRange> normals = normal_windows(f);
    const std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts facts;
    if (!expect_success("P1 normal windows", f, normals, no_exclusions,
                        &facts)) {
        return;
    }
    CHECK(facts.scope == AbiFactsScope::UnifiedFunction);
    CHECK(facts.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(facts.entry_live_in.mask() == 0);
    check_saved_registers(facts);
    check_stack_arg_slots(facts);

    CHECK(facts.normal_returns.size() == 1);
    if (!facts.normal_returns.empty()) {
        CHECK(facts.normal_returns[0].ea == f.ret_eas[0]);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 16);
        CHECK(!facts.normal_returns[0].tail_jump);
    }
    for (const NormalReturn& normal_return : facts.normal_returns) {
        CHECK(!(f.handler_begin <= normal_return.ea &&
                normal_return.ea < f.handler_end));
    }
    for (const CfgBlockFact& block : facts.cfg_blocks) {
        // A block must not overlap the handler gap (a block may end at the
        // gap begin or begin at the gap end).
        CHECK(!(block.begin < f.handler_end && f.handler_begin < block.end));
        CHECK(ea_in_windows(block.begin, normals));
    }

    // exit_writes = explicit body writes only (call clobber and prologue setup
    // are not explicit; saved EBX/ESI/EDI are excluded).
    CHECK(facts.exit_writes.contains(Reg::EAX));
    CHECK(facts.exit_writes.contains(Reg::ECX));
    CHECK(!facts.exit_writes.contains(Reg::EDX));
    CHECK(!facts.exit_writes.contains(Reg::EBX));
    CHECK(!facts.exit_writes.contains(Reg::ESI));
    CHECK(!facts.exit_writes.contains(Reg::EDI));

    CHECK(facts.call_sites.size() == 2);
    if (facts.call_sites.size() == 2) {
        const RegSet clobber =
            RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);
        const CallSiteFact& direct = facts.call_sites[0];
        CHECK(direct.ea == f.direct_call_ea);
        CHECK(direct.kind == CallTargetKind::Direct);
        CHECK(direct.target_ea == kCallTarget);
        CHECK(direct.target_reg == Reg::NONE);
        CHECK(direct.caller_saved_writes == clobber);
        const CallSiteFact& indirect = facts.call_sites[1];
        CHECK(indirect.ea == f.indirect_call_ea);
        CHECK(indirect.kind == CallTargetKind::Register);
        CHECK(indirect.target_reg == Reg::EAX);
        CHECK(indirect.target_ea == 0);
        CHECK(indirect.caller_saved_writes == clobber);
    }

    CHECK(facts.frame_local_aliases.size() == 1);
    if (!facts.frame_local_aliases.empty()) {
        const FrameLocalAlias& alias = facts.frame_local_aliases[0];
        CHECK(alias.ebp_disp == -0xC);
        CHECK(!alias.has_index);
        CHECK(alias.scale == 1);
        CHECK(!alias.stack_arg);
        CHECK(alias.lea_eas.size() == 1);
        if (!alias.lea_eas.empty()) {
            CHECK(alias.lea_eas[0] == f.node_lea_ea);
        }
    }
    CHECK(facts.arg_address_taken.empty());

    CHECK(facts.eh_region.has_eh_frame_prologue);
    const EhFramePrologueFacts& prologue = facts.eh_region.prologue;
    CHECK(prologue.push_minus_one_ea == f.push_minus_one_ea);
    CHECK(prologue.push_handler_ea == f.push_handler_ea);
    CHECK(prologue.handler_push_imm == kHandlerImm);
    CHECK(prologue.fs0_read_ea == f.fs0_read_ea);
    CHECK(prologue.fs0_push_ea == f.fs0_push_ea);
    CHECK(prologue.node_lea_ea == f.node_lea_ea);
    CHECK(prologue.node_ebp_disp == -0xC);
    CHECK(prologue.fs0_write_ea == f.fs0_write_ea);
    CHECK(prologue.esp_capture_ea == f.esp_capture_ea);
    CHECK(prologue.esp_capture_ebp_disp == -0x10);
    CHECK(facts.eh_region.normal_code_windows == normals);
    CHECK(facts.eh_region.excluded_ranges.empty());

    bool saw_gs_read = false;
    bool saw_abs_write = false;
    for (const MemoryRead& read : facts.memory_reads) {
        if (read.ea == f.gs_abs_read_ea) {
            saw_gs_read = true;
            CHECK(read.base == Reg::NONE);
            CHECK(read.disp == kGcCookieAddress);
            CHECK(read.width_bits == 32);
        }
    }
    for (const MemoryWrite& write : facts.memory_writes) {
        if (write.ea == f.abs_write_ea) {
            saw_abs_write = true;
            CHECK(write.base == Reg::NONE);
            CHECK(write.disp == kAbsWriteAddress);
            CHECK(write.width_bits == 32);
        }
    }
    CHECK(saw_gs_read);
    CHECK(saw_abs_write);
    CHECK(facts.flags_read == 0);
    CHECK((facts.flags_written &
           (codegen::kFlagCf | codegen::kFlagZf | codegen::kFlagSf |
            codegen::kFlagOf)) != 0);

    CHECK(facts.return_outputs.size() == facts.normal_returns.size() * 6);
    if (!facts.normal_returns.empty()) {
        const guest_ea ret_ea = facts.normal_returns[0].ea;
        const ReturnOutputFact* eax_out =
            find_return_output(facts, ret_ea, Reg::EAX);
        CHECK(eax_out != nullptr);
        if (eax_out != nullptr) {
            CHECK(eax_out->source == ReturnSourceKind::Explicit);
            CHECK(eax_out->source_ea == f.xor_eax_ea);
            CHECK(eax_out->fully_defined);
        }
        const ReturnOutputFact* edx_out =
            find_return_output(facts, ret_ea, Reg::EDX);
        CHECK(edx_out != nullptr);
        if (edx_out != nullptr) {
            // The last call (call eax) is EDX's last writer: call clobber is
            // a return source but is NOT in exit_writes.
            CHECK(edx_out->source == ReturnSourceKind::CallResult);
            CHECK(edx_out->source_ea == f.indirect_call_ea);
            CHECK(edx_out->fully_defined);
        }
        for (Reg reg : {Reg::EBX, Reg::ESI, Reg::EDI}) {
            const ReturnOutputFact* saved_out =
                find_return_output(facts, ret_ea, reg);
            CHECK(saved_out != nullptr);
            if (saved_out != nullptr) {
                CHECK(saved_out->source == ReturnSourceKind::Incoming);
                CHECK(saved_out->fully_defined);
            }
        }
    }
    check_expected_abi(facts, 1);

    // The same ABI facts from nonnormal-only input (handler gap derived).
    std::vector<EhFactsExclusion> exclusions = {
        {f.handler_begin, f.handler_end, EhFactsExclusionKind::Handler}};
    std::vector<CodeRange> no_normals;
    AbiFacts facts2;
    if (expect_success("P1 nonnormal-only input", f, no_normals, exclusions,
                       &facts2)) {
        CHECK(facts2.eh_region.excluded_ranges.size() == 1);
        if (!facts2.eh_region.excluded_ranges.empty()) {
            CHECK(facts2.eh_region.excluded_ranges[0].kind ==
                  EhFactsExclusionKind::Handler);
        }
        CHECK(facts2.eh_region.normal_code_windows == normals);
        CHECK(same_core_abi_facts(facts, facts2));
    }

    // Both inputs disjoint: normal windows win, exclusions are recorded.
    AbiFacts facts3;
    if (expect_success("P1 both inputs", f, normals, exclusions, &facts3)) {
        CHECK(facts3.eh_region.excluded_ranges.size() == 1);
        CHECK(facts3.eh_region.normal_code_windows == normals);
        CHECK(same_core_abi_facts(facts, facts3));
    }
}

void case_n1_window_empty() {
    const Fixture f = make_fixture(FixtureOptions{});
    std::vector<CodeRange> no_normals;
    std::vector<EhFactsExclusion> no_exclusions;
    expect_failure("N1 empty windows", f, no_normals, no_exclusions,
                   "gen.layout_mismatch", "gen_function_range", std::nullopt);
}

void case_window_contracts() {
    const Fixture f = make_fixture(FixtureOptions{});
    const std::vector<CodeRange> normals = normal_windows(f);
    std::vector<CodeRange> no_normals;

    // Invalid non-normal range (begin >= end).
    std::vector<EhFactsExclusion> reversed = {
        {f.handler_begin, f.handler_begin, EhFactsExclusionKind::Handler}};
    expect_failure("windows: empty exclusion range", f, no_normals, reversed,
                   "gen.layout_mismatch", "gen_function_range", std::nullopt);

    // Normal and non-normal inputs overlap.
    std::vector<EhFactsExclusion> overlap = {
        {f.entry, static_cast<guest_ea>(f.entry + 1),
         EhFactsExclusionKind::Handler}};
    expect_failure("windows: overlap normal/exclusion", f, normals, overlap,
                   "gen.layout_mismatch", "gen_function_range", std::nullopt);

    // nonnormal-only covering the entry leaves no normal window.
    std::vector<EhFactsExclusion> covers_entry = {
        {f.entry, f.handler_begin, EhFactsExclusionKind::Other}};
    expect_failure("windows: exclusion covers entry", f, no_normals,
                   covers_entry, "gen.layout_mismatch", "gen_function_range",
                   std::nullopt);

    // Normal range list violating the 03-multirange contract.
    std::vector<CodeRange> bad_ranges = {
        CodeRange{static_cast<guest_ea>(f.entry + 1), f.handler_begin, 0,
                  RangeRole::NormalBody},
        CodeRange{f.handler_end, f.end, 0, RangeRole::NormalBody}};
    std::vector<EhFactsExclusion> no_exclusions;
    expect_failure("windows: normal range contract", f, bad_ranges,
                   no_exclusions, "gen.layout_mismatch", "gen_function_range",
                   std::nullopt);
}

void case_n2_handler_inside_window() {
    const Fixture f = make_fixture(FixtureOptions{});
    const std::vector<CodeRange> whole = {
        CodeRange{f.entry, f.end, 0, RangeRole::NormalBody}};
    const std::vector<EhFactsExclusion> no_exclusions;
    // The handler block becomes unreachable (the normal jmp bypasses it), so
    // including the gap in the normal window is loudly rejected.
    expect_failure("N2 handler inside normal window", f, whole,
                   no_exclusions, "gen.form_unsupported",
                   "gen_unreachable", f.handler_begin);
}

void case_n3_plain_ebp_frame() {
    // R2 S4: the legacy EH-only provenance rejection is deleted. A plain
    // standard EBP frame is a positive case of the single unified analyzer.
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; mov esp,ebp; pop ebp; ret
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0x45,
                                  0x08, 0x8B, 0xE5, 0x5D, 0xC3};
    const guest_ea entry = kEntry;
    const guest_ea end = static_cast<guest_ea>(entry + code.size());
    std::vector<CodeRange> normals = {
        CodeRange{entry, end, 0, RangeRole::NormalBody}};
    std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "pre";
    diagnostic.code = "pre";
    const bool ok =
        analyze_raw(code, entry, normals, no_exclusions, &out, &diagnostic);
    CHECK(ok);
    if (!ok) {
        return;
    }
    // Success leaves the caller's diagnostic untouched; the facts are the
    // canonical projection of the unified analysis.
    CHECK(diagnostic.phase == "pre");
    CHECK(diagnostic.code == "pre");
    CHECK(out.scope == AbiFactsScope::UnifiedFunction);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.entry_live_in.mask() == 0);
    CHECK(!out.eh_region.has_eh_frame_prologue);
    CHECK(out.stack_arg_reads.size() == 1);
    if (out.stack_arg_reads.size() == 1) {
        CHECK(out.stack_arg_reads[0].ebp_disp == 8);
        CHECK(out.stack_arg_reads[0].width_bits == 32);
        CHECK(!out.stack_arg_reads[0].written_before_read);
    }
    CHECK(out.normal_returns.size() == 1);
    if (out.normal_returns.size() == 1) {
        CHECK(out.normal_returns[0].ea == static_cast<guest_ea>(entry + 9));
        CHECK(out.normal_returns[0].ret_imm_bytes == 0);
        CHECK(!out.normal_returns[0].tail_jump);
    }
    CHECK(out.exit_writes.contains(Reg::EAX));
    CHECK(out.call_sites.empty());
    CHECK(out.saved_restored.empty());
}

void case_frameless_no_eh_region() {
    // Restricted frameless shape (entry saves, call, cleanup, restore): the
    // projection is NoStackAccess and carries no EH prologue/region (no
    // EhEmitPlan is needed), while the existing EH positives above stay
    // unchanged.
    const std::vector<u8> code = {
        0x56, 0x57,                    // push esi; push edi
        0x8B, 0xF9,                    // mov edi,ecx
        0x8D, 0x77, 0x10,              // lea esi,[edi+10h]
        0x56, 0x6A, 0x04,              // push esi; push 4
        0xE8, 0x00, 0x00, 0x00, 0x00,  // call next (opaque direct)
        0x83, 0xC4, 0x08,              // add esp,8
        0x5F, 0x5E,                    // pop edi; pop esi
        0xC3};                         // ret
    const guest_ea entry = kEntry;
    const guest_ea end = static_cast<guest_ea>(entry + code.size());
    std::vector<CodeRange> normals = {
        CodeRange{entry, end, 0, RangeRole::NormalBody}};
    std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "pre";
    diagnostic.code = "pre";
    const bool ok =
        analyze_raw(code, entry, normals, no_exclusions, &out, &diagnostic);
    CHECK(ok);
    if (!ok) {
        return;
    }
    CHECK(diagnostic.phase == "pre");
    CHECK(diagnostic.code == "pre");
    CHECK(out.scope == AbiFactsScope::UnifiedFunction);
    CHECK(out.stack_base_model == StackBaseModel::NoStackAccess);
    CHECK(!out.frame_unknown);
    CHECK(out.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(out.saved_restored.size() == 2);
    CHECK(out.call_sites.size() == 1);
    CHECK(out.stack_arg_reads.empty());
    CHECK(out.frame_local_aliases.empty());
    CHECK(!out.eh_region.has_eh_frame_prologue);
    CHECK(out.eh_region.prologue.push_minus_one_ea == 0);
    CHECK(out.eh_region.prologue.node_lea_ea == 0);
    CHECK(out.eh_region.prologue.fs0_write_ea == 0);
    CHECK(out.eh_region.normal_code_windows == normals);
    CHECK(out.eh_region.excluded_ranges.empty());
}

void case_n4_call_only_eax() {
    FixtureOptions options;
    options.call_only_eax = true;
    const Fixture f = make_fixture(options);
    const std::vector<CodeRange> normals = normal_windows(f);
    const std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts facts;
    if (!expect_success("N4 call-only-EAX analyze", f, normals, no_exclusions,
                        &facts)) {
        return;
    }
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.scope == AbiFactsScope::UnifiedFunction);
    check_stack_arg_slots(facts);
    // Prologue/GS/node EAX setup writes and the opaque calls' EAX clobbers are
    // not explicit body writes; no body instruction writes EAX.
    CHECK(!facts.exit_writes.contains(Reg::EAX));
    CHECK(facts.exit_writes.contains(Reg::ECX));
    CHECK(facts.exit_writes.contains(Reg::EDX));
    CHECK(!facts.exit_writes.contains(Reg::EBX));
    CHECK(!facts.exit_writes.contains(Reg::ESI));
    CHECK(!facts.exit_writes.contains(Reg::EDI));
    CHECK(facts.call_sites.size() == 2);
    for (const CallSiteFact& call : facts.call_sites) {
        CHECK(call.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    }
    CHECK(!facts.normal_returns.empty());
    if (!facts.normal_returns.empty()) {
        const ReturnOutputFact* eax_out =
            find_return_output(facts, facts.normal_returns[0].ea, Reg::EAX);
        CHECK(eax_out != nullptr);
        if (eax_out != nullptr) {
            CHECK(eax_out->source == ReturnSourceKind::CallResult);
            CHECK(eax_out->fully_defined);
        }
    }
    // 02 inference must reject the missing EAX explicit/exit marker.
    abi::GuestAbi out;
    out.id = 0xDEADBEEFu;
    abi::AbiInferenceError error;
    const bool ok = infer_from_facts(facts, &out, &error);
    CHECK(!ok);
    if (!ok) {
        CHECK(error.form == "facts_exit_writes");
        CHECK(!error.reason.empty());
    }
    CHECK(out.id == 0xDEADBEEFu);
}

void case_n5a_save_not_restored() {
    FixtureOptions options;
    options.save_not_restored = true;
    const Fixture f = make_fixture(options);
    const std::vector<CodeRange> normals = normal_windows(f);
    const std::vector<EhFactsExclusion> no_exclusions;
    expect_failure("N5a save not restored", f, normals, no_exclusions,
                   "gen.form_unsupported", "eh_frame_epilogue",
                   f.mov_esp_ebp_ea);
}

void case_n5b_branch_into_gap() {
    FixtureOptions options;
    options.branch_to_gap = true;
    const Fixture f = make_fixture(options);
    const std::vector<CodeRange> normals = normal_windows(f);
    const std::vector<EhFactsExclusion> no_exclusions;
    expect_failure("N5b branch into gap", f, normals, no_exclusions,
                   "gen.form_unsupported", "gen_branch_target", f.jmp_ea);
}

void case_n6_multi_return() {
    FixtureOptions options;
    options.multi_return = true;
    const Fixture f = make_fixture(options);
    const std::vector<CodeRange> normals = normal_windows(f);
    const std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts facts;
    if (!expect_success("N6 multi-return", f, normals, no_exclusions, &facts)) {
        return;
    }
    CHECK(facts.normal_returns.size() == 2);
    CHECK(facts.return_outputs.size() == 12);
    for (const NormalReturn& normal_return : facts.normal_returns) {
        CHECK(normal_return.ret_imm_bytes == 16);
        CHECK(!normal_return.tail_jump);
    }
    if (facts.normal_returns.size() == 2) {
        CHECK(facts.normal_returns[0].ea == f.ret_eas[0]);
        CHECK(facts.normal_returns[1].ea == f.ret_eas[1]);
    }
    CHECK(facts.entry_live_in.mask() == 0);
    check_stack_arg_slots(facts);
    check_saved_registers(facts);
    check_expected_abi(facts, 2);
}

void case_16bit_test_low_half() {
    // mov al,0; mov ah,0; test ax,ax: only the low 16 bits of EAX are defined
    // before the 16-bit test. A 16-bit read stays defined; a mistaken 32-bit
    // read would mark EAX as an entry live-in. The test must not define the
    // high half (return fully_defined stays false) and must not write EAX.
    const std::vector<u8> body = {0xB0, 0x00, 0xB4, 0x00,
                                  0x66, 0x85, 0xC0};
    MiniFixture mini =
        make_mini_fixture(body, static_cast<u8>(Gpr32::Ecx),
                          static_cast<u8>(Gpr32::Edx));
    mini.mov_al_ea = mini.body_begin;
    mini.mov_ah_ea = static_cast<guest_ea>(mini.body_begin + 2);
    mini.test_ea = static_cast<guest_ea>(mini.body_begin + 4);
    const Fixture f = mini_as_fixture(mini);
    const std::vector<CodeRange> normals =
        whole_window(mini.entry, mini.end);
    const std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts facts;
    if (!expect_success("16-bit test low-half", f, normals, no_exclusions,
                        &facts)) {
        return;
    }
    CHECK(facts.scope == AbiFactsScope::UnifiedFunction);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.normal_returns.size() == 1);
    CHECK(facts.flags_read == 0);
    CHECK((facts.flags_written &
           (codegen::kFlagCf | codegen::kFlagZf | codegen::kFlagSf |
            codegen::kFlagOf)) ==
          (codegen::kFlagCf | codegen::kFlagZf | codegen::kFlagSf |
           codegen::kFlagOf));
    CHECK(facts.exit_writes.contains(Reg::EAX));  // AL/AH are explicit writes
    const ReturnOutputFact* eax_out =
        find_return_output(facts, mini.ret_ea, Reg::EAX);
    CHECK(eax_out != nullptr);
    if (eax_out != nullptr) {
        // The 16-bit test must not define EAX's high 16 bits.
        CHECK(!eax_out->fully_defined);
        CHECK(eax_out->source == ReturnSourceKind::Explicit);
        CHECK(eax_out->source_ea == mini.mov_ah_ea);
    }
}

void case_16bit_test_no_gpr_write() {
    // The prologue sets up EAX (full 32 bits) as frame setup; the body is only
    // `test ax,ax`. The test must not create an explicit EAX write (exit_writes
    // stays EAX-free) and must leave the last writer as PrologueSetup.
    const std::vector<u8> body = {0x66, 0x85, 0xC0};
    MiniFixture mini =
        make_mini_fixture(body, static_cast<u8>(Gpr32::Eax),
                          static_cast<u8>(Gpr32::Edx));
    mini.test_ea = mini.body_begin;
    const Fixture f = mini_as_fixture(mini);
    const std::vector<CodeRange> normals =
        whole_window(mini.entry, mini.end);
    const std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts facts;
    if (!expect_success("16-bit test no GPR write", f, normals,
                        no_exclusions, &facts)) {
        return;
    }
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(!facts.exit_writes.contains(Reg::EAX));
    CHECK(facts.flags_read == 0);
    CHECK((facts.flags_written &
           (codegen::kFlagCf | codegen::kFlagZf | codegen::kFlagSf |
            codegen::kFlagOf)) ==
          (codegen::kFlagCf | codegen::kFlagZf | codegen::kFlagSf |
           codegen::kFlagOf));
    const ReturnOutputFact* eax_out =
        find_return_output(facts, mini.ret_ea, Reg::EAX);
    CHECK(eax_out != nullptr);
    if (eax_out != nullptr) {
        CHECK(eax_out->source == ReturnSourceKind::PrologueSetup);
        CHECK(eax_out->fully_defined);
    }
}

void case_16bit_exception_negatives() {
    const std::vector<EhFactsExclusion> no_exclusions;
    auto check_rejected = [&](const char* label,
                              const std::vector<u8>& body) {
        MiniFixture mini =
            make_mini_fixture(body, static_cast<u8>(Gpr32::Ecx),
                              static_cast<u8>(Gpr32::Edx));
        const Fixture f = mini_as_fixture(mini);
        const std::vector<CodeRange> normals =
            whole_window(mini.entry, mini.end);
        expect_failure(label, f, normals, no_exclusions,
                       "gen.form_unsupported", "gen_instruction",
                       mini.body_begin);
    };
    // The 16-bit register test exception is narrow: other 16-bit forms and
    // other legacy prefixes must stay loud failures.
    check_rejected("16-bit cmp ax,ax rejected", {0x66, 0x39, 0xC0});
    check_rejected("16-bit mov ax,imm16 rejected", {0x66, 0xB8, 0x00, 0x00});
    // `lock add [eax],ecx` is a valid lock-prefixed encoding; the scope must
    // reject the prefix loudly (this is not a decode error).
    check_rejected("lock prefix rejected", {0xF0, 0x01, 0x08});
}

void case_loop_direct_branch() {
    // mov ecx,2; loop: inc ecx; cmp ecx,4; jl loop; jmp next.
    const std::vector<u8> body = {
        0xB9, 0x02, 0x00, 0x00, 0x00,  // mov ecx,2
        0x41,                          // inc ecx (loop start)
        0x83, 0xF9, 0x04,              // cmp ecx,4
        0x7C, 0xFA,                    // jl loop start (-6)
        0xEB, 0x00};                   // jmp next
    MiniFixture mini =
        make_mini_fixture(body, static_cast<u8>(Gpr32::Ecx),
                          static_cast<u8>(Gpr32::Edx));
    mini.loop_start = static_cast<guest_ea>(mini.body_begin + 5);
    mini.jl_ea = static_cast<guest_ea>(mini.body_begin + 9);
    mini.jmp_ea = static_cast<guest_ea>(mini.body_begin + 11);
    const Fixture f = mini_as_fixture(mini);
    const std::vector<CodeRange> normals =
        whole_window(mini.entry, mini.end);
    const std::vector<EhFactsExclusion> no_exclusions;
    AbiFacts facts;
    if (!expect_success("loop direct branch", f, normals, no_exclusions,
                        &facts)) {
        return;
    }
    CHECK(facts.scope == AbiFactsScope::UnifiedFunction);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.normal_returns.size() == 1);
    if (!facts.normal_returns.empty()) {
        CHECK(facts.normal_returns[0].ea == mini.ret_ea);
    }
    CHECK(facts.branches.size() == 2);
    bool saw_loop_backedge = false;
    bool saw_forward_jmp = false;
    for (const BranchFact& branch : facts.branches) {
        if (branch.ea == mini.jl_ea && branch.conditional &&
            branch.condition == Cond::L && branch.target == mini.loop_start &&
            branch.target < branch.ea) {
            saw_loop_backedge = true;
        }
        if (branch.ea == mini.jmp_ea && !branch.conditional &&
            branch.target == static_cast<guest_ea>(mini.body_begin + 13)) {
            saw_forward_jmp = true;
        }
    }
    CHECK(saw_loop_backedge);
    CHECK(saw_forward_jmp);
    CHECK(facts.exit_writes.contains(Reg::ECX));
    CHECK(facts.saved_restored.empty());
}

void case_gs_push_cookie() {
    // Standard C++ EH prologue whose GS cookie triple ends in `push eax`
    // instead of `mov [ebp-0x14],eax`: the cookie is a stack temp, not an EBP
    // local slot, and the epilogue pops it with `pop ecx`.
    constexpr guest_ea kBase = 0x70004000u;
    Asm a(kBase);
    a.emit({0x55, 0x8B, 0xEC});
    const guest_ea push_minus_one_ea = a.ea();
    a.emit({0x6A, 0xFF});
    const guest_ea push_handler_ea = a.ea();
    a.emit({0x68});
    a.le32(kHandlerImm);
    const guest_ea fs0_read_ea = a.ea();
    a.emit({0x64, 0xA1, 0, 0, 0, 0});
    const guest_ea fs0_push_ea = a.ea();
    a.emit({0x50});
    a.emit({0x83, 0xEC, 0x20});
    a.emit({0x53, 0x56, 0x57});  // push ebx/esi/edi
    a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});
    a.emit({0x33, 0xC5});
    const guest_ea gs_push_ea = a.ea();
    a.emit({0x50});
    const guest_ea node_lea_ea = a.ea();
    a.emit({0x8D, 0x45, 0xF4});
    const guest_ea fs0_write_ea = a.ea();
    a.emit({0x64, 0xA3, 0, 0, 0, 0});
    a.emit({0xB8, 0x01, 0x00, 0x00, 0x00});  // body mov eax,1
    a.emit({0x8B, 0x4D, 0xF4});              // mov ecx,[ebp-0xC]
    const guest_ea epilogue_fs0_ea = a.ea();
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});
    a.emit({0x59});                          // pop ecx (GS temp)
    a.emit({0x5F, 0x5E, 0x5B});              // pop edi/esi/ebx
    a.emit({0x8B, 0xE5, 0x5D, 0xC3});
    const guest_ea end = a.ea();
    const std::vector<u8> code = a.code;

    const std::vector<CodeRange> normals = whole_window(kBase, end);
    const std::vector<EhFactsExclusion> no_exclusions;
    const codegen::FunctionAnalysisOptions options =
        make_options(normals, no_exclusions);
    codegen::FunctionAnalysis analysis;
    Diagnostic diagnostic;
    if (!codegen::analyze_function(bytes_span(code), kBase, options, &analysis,
                                   &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL gs push cookie: analyze failed code=%s form=%s "
                     "reason=%s\n",
                     diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return;
    }
    const AbiFacts facts = codegen::abi_facts_from_analysis(analysis);
    CHECK(facts.eh_region.has_eh_frame_prologue);
    const EhFramePrologueFacts& prologue = facts.eh_region.prologue;
    CHECK(prologue.push_minus_one_ea == push_minus_one_ea);
    CHECK(prologue.push_handler_ea == push_handler_ea);
    CHECK(prologue.handler_push_imm == kHandlerImm);
    CHECK(prologue.fs0_read_ea == fs0_read_ea);
    CHECK(prologue.fs0_push_ea == fs0_push_ea);
    CHECK(prologue.node_lea_ea == node_lea_ea);
    CHECK(prologue.node_ebp_disp == -0xC);
    CHECK(prologue.fs0_write_ea == fs0_write_ea);

    CHECK(analysis.facts.segment_accesses.size() == 3);
    if (analysis.facts.segment_accesses.size() == 3) {
        const auto& accesses = analysis.facts.segment_accesses;
        CHECK(accesses[0].site_ea == fs0_read_ea);
        CHECK(accesses[0].access == codegen::SegmentAccessFact::Access::Read);
        CHECK(accesses[0].eh_node);
        CHECK(accesses[1].site_ea == fs0_write_ea);
        CHECK(accesses[1].access ==
              codegen::SegmentAccessFact::Access::Write);
        CHECK(accesses[1].eh_node);
        CHECK(accesses[2].site_ea == epilogue_fs0_ea);
        CHECK(accesses[2].access ==
              codegen::SegmentAccessFact::Access::Write);
        CHECK(!accesses[2].eh_node);
    }

    RegSet saved;
    for (const SavedRestored& item : facts.saved_restored) {
        saved.add(item.reg);
        CHECK(!item.restore_eas.empty());
    }
    CHECK(saved == RegSet::of(Reg::EBX).with(Reg::ESI).with(Reg::EDI));
    CHECK(!saved.contains(Reg::EAX));
    CHECK(!facts.entry_live_in.contains(Reg::EAX));
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes.contains(Reg::EAX));

    bool has_gs_local_slot = false;
    for (const auto& slot : analysis.facts.local_slots) {
        if (slot.ebp_disp == -0x14) {
            has_gs_local_slot = true;
        }
    }
    CHECK(!has_gs_local_slot);

    bool saw_push = false;
    bool saw_eax_read = false;
    for (const auto& fact : analysis.facts.insn_definedness) {
        if (fact.ea != gs_push_ea) {
            continue;
        }
        saw_push = true;
        for (const auto& read : fact.gpr_reads) {
            if (read.reg == Reg::EAX) {
                saw_eax_read = true;
                CHECK(read.missing_mask == 0);
            }
        }
    }
    CHECK(saw_push);
    CHECK(saw_eax_read);
}

void test_synthetic() {
    case_p1_standard();
    case_n1_window_empty();
    case_window_contracts();
    case_n2_handler_inside_window();
    case_n3_plain_ebp_frame();
    case_frameless_no_eh_region();
    case_n4_call_only_eax();
    case_n5a_save_not_restored();
    case_n5b_branch_into_gap();
    case_n6_multi_return();
    case_16bit_test_low_half();
    case_16bit_test_no_gpr_write();
    case_16bit_exception_negatives();
    case_loop_direct_branch();
    case_gs_push_cookie();
}

// ---------------------------------------------------------------------------
// Real AGE asset branch.
// ---------------------------------------------------------------------------

bool read_image_bytes(const loader::PeImage& image, guest_ea begin, guest_ea end,
                      std::vector<u8>* out) {
    out->clear();
    out->reserve(static_cast<std::size_t>(end - begin));
    for (guest_ea ea = begin; ea < end; ++ea) {
        if (ea < image.image_base) {
            return false;
        }
        const u32 rva = ea - image.image_base;
        const loader::PeSection* section = image.section_of_rva(rva);
        if (section == nullptr) {
            return false;
        }
        const u64 delta = static_cast<u64>(rva) - section->va;
        if (delta >= section->raw_size || delta >= section->vsize) {
            return false;
        }
        const u64 offset = static_cast<u64>(section->raw_offset) + delta;
        if (offset >= image.bytes.size()) {
            return false;
        }
        out->push_back(image.bytes[static_cast<std::size_t>(offset)]);
    }
    return true;
}

void expect_real_failure(const Diagnostic& diagnostic, const char* label) {
    std::fprintf(stderr, "FAIL %s: code=%s form=%s reason=%s\n", label,
                 diagnostic.code.c_str(),
                 diagnostic.form.value_or("").c_str(),
                 diagnostic.reason.c_str());
    ++g_failures;
}

void test_real_asset(const std::string& asset) {
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[eh-facts-real] asset=%s loaded=%s error='%s'\n",
                asset.c_str(), loaded ? "yes" : "no", error.c_str());
    CHECK(loaded);
    if (!loaded) {
        return;
    }
    constexpr guest_ea kWinMainEa = 0x004BA890u;
    constexpr guest_ea kTmainEa = 0x004EDA71u;
    const guest_ea entry_ea = image.image_base + image.entry_rva;

    const std::vector<guest_ea> others = {entry_ea, kTmainEa};
    codegen::FunctionExtentInputs extent_inputs;
    extent_inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    codegen::FunctionExtent extent;
    codegen::recover_function_extent(image, 0, kWinMainEa, extent_inputs,
                                     &extent, &error);
    const bool extent_ok = error.empty() && !extent.normal_ranges.empty();
    std::printf("[eh-facts-real] winmain extent complete=%d ranges=%zu "
                "insns=%zu error='%s'\n",
                extent.complete ? 1 : 0, extent.normal_ranges.size(),
                extent.reachable_instructions, error.c_str());
    CHECK(extent_ok);
    if (!extent_ok) {
        return;
    }
    for (const CodeRange& range : extent.normal_ranges) {
        std::printf("[eh-facts-real] range [0x%08X,0x%08X)\n",
                    static_cast<unsigned>(range.begin),
                    static_cast<unsigned>(range.end));
    }
    CHECK(extent.normal_ranges.front().begin == kWinMainEa);
    CHECK(extent.complete == extent.gaps.empty());

    const guest_ea hull_begin = extent.normal_ranges.front().begin;
    const guest_ea hull_end = extent.normal_ranges.back().end;
    std::vector<u8> hull;
    const bool read_ok = read_image_bytes(image, hull_begin, hull_end, &hull);
    CHECK(read_ok);
    if (!read_ok) {
        return;
    }

    // First input: the extent's normal ranges (normal windows authoritative).
    // R2 S4: unified analyze_function + abi_facts_from_analysis is the only
    // entry (the legacy EH-frame adapter/scope is deleted).
    codegen::FunctionAnalysisOptions options;
    options.normal_ranges = std::span<const CodeRange>(
        extent.normal_ranges.data(), extent.normal_ranges.size());
    codegen::FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool ok = codegen::analyze_function(
        std::span<const u8>(hull.data(), hull.size()), hull_begin, options,
        &analysis, &diagnostic);
    std::printf("[eh-facts-real] normal-windows ok=%d code=%s form=%s "
                "reason=%s\n",
                ok ? 1 : 0, diagnostic.code.c_str(),
                diagnostic.form.value_or("").c_str(),
                diagnostic.reason.c_str());
    CHECK(ok);
    if (!ok) {
        expect_real_failure(diagnostic, "real normal-windows analyze");
        return;
    }
    CHECK(analysis.function_ea == kWinMainEa);
    CHECK(analysis.normal_ranges == extent.normal_ranges);
    const AbiFacts facts = codegen::abi_facts_from_analysis(analysis);

    CHECK(facts.scope == AbiFactsScope::UnifiedFunction);
    CHECK(facts.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(facts.entry_live_in.mask() == 0);
    check_saved_registers(facts);
    check_stack_arg_slots(facts);
    CHECK(facts.exit_writes.contains(Reg::EAX));
    CHECK(!facts.exit_writes.contains(Reg::EBX));
    CHECK(!facts.exit_writes.contains(Reg::ESI));
    CHECK(!facts.exit_writes.contains(Reg::EDI));
    CHECK(facts.arg_address_taken.empty());
    CHECK(facts.normal_returns.size() == 1);
    if (facts.normal_returns.size() == 1) {
        CHECK(facts.normal_returns[0].ret_imm_bytes == 16);
        CHECK(!facts.normal_returns[0].tail_jump);
    }
    CHECK(facts.eh_region.has_eh_frame_prologue);
    CHECK(facts.eh_region.normal_code_windows == extent.normal_ranges);
    CHECK(facts.eh_region.excluded_ranges.empty());
    CHECK(!facts.call_sites.empty());
    bool have_direct = false;
    bool have_register = false;
    bool have_memory = false;
    for (const CallSiteFact& call : facts.call_sites) {
        have_direct = have_direct || call.kind == CallTargetKind::Direct;
        have_register = have_register || call.kind == CallTargetKind::Register;
        have_memory = have_memory || call.kind == CallTargetKind::Memory;
    }
    CHECK(have_direct);
    CHECK(have_register);
    CHECK(have_memory);
    // Narrow current-WinMain vtable recognition: the 19 confirmed vtable
    // Register calls become Direct with the confirmed target and keep their
    // setup nodes; out-of-scope indirect calls stay Register/Memory.
    {
        auto find_call = [&](guest_ea ea) -> const CallSiteFact* {
            for (const CallSiteFact& call : facts.call_sites) {
                if (call.ea == ea) {
                    return &call;
                }
            }
            return nullptr;
        };
        struct VtableSite {
            guest_ea ea;
            guest_ea target;
            std::size_t args;
        };
        const VtableSite sites[] = {
            {0x004BAB63u, 0x00401C60u, 1}, {0x004BAED7u, 0x00401C60u, 1},
            {0x004BAFEBu, 0x00401C60u, 1}, {0x004BB3FDu, 0x00401C60u, 1},
            {0x004BB5D4u, 0x00401C60u, 1}, {0x004BAB75u, 0x00414A90u, 1},
            {0x004BAEE9u, 0x00414A90u, 1}, {0x004BB001u, 0x00414A90u, 1},
            {0x004BB0A6u, 0x00414A90u, 1}, {0x004BB530u, 0x00414A90u, 1},
            {0x004BB5E6u, 0x00414A90u, 1}, {0x004BAF20u, 0x004904D0u, 1},
            {0x004BB0E5u, 0x004904D0u, 1}, {0x004BB430u, 0x004904D0u, 1},
            {0x004BACF6u, 0x00492AB0u, 2}, {0x004BB13Fu, 0x00492AB0u, 2},
            {0x004BAC02u, 0x00492B00u, 2}, {0x004BAC74u, 0x00492B00u, 2},
            {0x004BB4A9u, 0x00492BE0u, 2}};
        for (const VtableSite& site : sites) {
            const CallSiteFact* call = find_call(site.ea);
            CHECK(call != nullptr);
            if (call == nullptr) {
                continue;
            }
            CHECK(call->kind == CallTargetKind::Direct);
            CHECK(call->target_ea == site.target);
            CHECK(call->args_across_ecx_setup);
            CHECK(call->args.size() == site.args);
            CHECK(!call->has_cleanup);
        }
        const CallSiteFact* arg_call = find_call(0x004BAB63u);
        CHECK(arg_call != nullptr);
        if (arg_call != nullptr) {
            CHECK(arg_call->args.size() == 1);
            if (arg_call->args.size() == 1) {
                CHECK(arg_call->args[0].kind ==
                      codegen::CallArgFact::Kind::Imm32);
                CHECK(arg_call->args[0].imm == 1u);
                CHECK(arg_call->args[0].source_ea == 0x004BAB5Du);
            }
        }
        // The vtable load, ECX this setup, and slot load stay ordinary nodes;
        // the push is claimed as the call argument.
        bool saw_vtable_load = false;
        bool saw_this_setup = false;
        bool saw_slot_load = false;
        bool saw_push_arg = false;
        for (const codegen::ValidatedInsn& insn : analysis.insns) {
            if (insn.insn.ea == 0x004BAB5Bu) {
                saw_vtable_load =
                    insn.role == codegen::InsnRole::Direct &&
                    insn.structure == codegen::StructuralKind::None;
            } else if (insn.insn.ea == 0x004BAB5Fu) {
                saw_this_setup = insn.role == codegen::InsnRole::Direct &&
                                 insn.structure == codegen::StructuralKind::None;
            } else if (insn.insn.ea == 0x004BAB61u) {
                saw_slot_load = insn.role == codegen::InsnRole::Direct &&
                                insn.structure == codegen::StructuralKind::None;
            } else if (insn.insn.ea == 0x004BAB5Du) {
                saw_push_arg =
                    insn.structure == codegen::StructuralKind::PushCallArg;
            }
        }
        CHECK(saw_vtable_load);
        CHECK(saw_this_setup);
        CHECK(saw_slot_load);
        CHECK(saw_push_arg);
        const CallSiteFact* global_fn_0 = find_call(0x004BB0F7u);
        const CallSiteFact* global_fn_1 = find_call(0x004BB5C2u);
        const CallSiteFact* dynamic_api = find_call(0x004BB467u);
        const CallSiteFact* import_slot = find_call(0x004BB456u);
        CHECK(global_fn_0 != nullptr &&
              global_fn_0->kind == CallTargetKind::Memory);
        CHECK(global_fn_1 != nullptr &&
              global_fn_1->kind == CallTargetKind::Memory);
        CHECK(dynamic_api != nullptr &&
              dynamic_api->kind == CallTargetKind::Register);
        CHECK(import_slot != nullptr &&
              import_slot->kind == CallTargetKind::Memory);
    }
    CHECK(!facts.cfg_blocks.empty());
    CHECK(!facts.branches.empty());

    // Parent ruling: only EAX's return_output entry existence and
    // fully_defined are asserted here (not its source kind or call EA).
    if (!facts.normal_returns.empty()) {
        const guest_ea ret_ea = facts.normal_returns[0].ea;
        const ReturnOutputFact* eax_out =
            find_return_output(facts, ret_ea, Reg::EAX);
        CHECK(eax_out != nullptr);
        if (eax_out != nullptr) {
            CHECK(eax_out->fully_defined);
        }
    }
    check_expected_abi(facts, 1);

    std::printf("[eh-facts-real] stack_args=%zu saved=%zu calls=%zu "
                "returns=%zu exit_writes_mask=0x%08X\n",
                facts.stack_arg_reads.size(), facts.saved_restored.size(),
                facts.call_sites.size(), facts.normal_returns.size(),
                static_cast<unsigned>(facts.exit_writes.mask()));

    // R2 S4: the old adapter-vs-unified self-comparison is deleted (after the
    // adapter removal both sides were the same analyze_function +
    // abi_facts_from_analysis). The real WinMain reads below come directly
    // from the unified analysis. No count/EA is pinned here.
    {
        // Local definedness: only the seeded slots [ebp-0xC] (fs:[0] push)
        // and [ebp-0x14] (GS cookie store) are asserted missing==0.
        // The S2b real differential found other non-seed local reads with
        // missing bytes (22 reads of [ebp-0x318], whose writes happen in a
        // callee through an escaped address — analysis conservatism — plus
        // 1 read of the never-written [ebp-0x324]); they are reported below,
        // not flattened to zero and not seeded. No count/EA is pinned; the
        // WinMain generation-validation positive remains blocked on the S2b
        // review M1 decision.
        std::size_t local_reads = 0;
        std::size_t other_local_missing_reads = 0;
        std::size_t local_writes_324 = 0;
        std::size_t local_writes_318 = 0;
        bool read_node_slot = false;
        bool read_gs_slot = false;
        bool node_slot_missing = false;
        bool gs_slot_missing = false;
        for (const auto& fact : analysis.facts.insn_definedness) {
            for (const auto& access : fact.local_accesses) {
                if (access.write && access.ebp_disp == -804) {
                    ++local_writes_324;
                }
                if (access.write && access.ebp_disp == -792) {
                    ++local_writes_318;
                }
                if (!access.read) {
                    continue;
                }
                ++local_reads;
                if (access.ebp_disp == -0xC) {
                    read_node_slot = true;
                    node_slot_missing =
                        node_slot_missing || access.missing_mask != 0;
                } else if (access.ebp_disp == -0x14) {
                    read_gs_slot = true;
                    gs_slot_missing =
                        gs_slot_missing || access.missing_mask != 0;
                } else if (access.missing_mask != 0) {
                    ++other_local_missing_reads;
                }
            }
        }
        CHECK(!node_slot_missing);
        CHECK(!gs_slot_missing);
        CHECK(read_node_slot);
        CHECK(read_gs_slot);
        // The non-seed local missing facts are still recorded (the S2b
        // finding of 23 such reads, including the escaped-address slot and
        // the never-written slot); they are not asserted to be zero and the
        // count is not pinned.
        CHECK(other_local_missing_reads != 0);
        // EBP+index frame accesses are canonical facts: every indexed access
        // is DynamicUnresolved/fail_closed (never folded to a fixed slot); the
        // WinMain byte-indexed writes are present; the bridge returns false
        // and lists them as unresolved.
        std::size_t indexed_facts = 0;
        std::size_t indexed_byte_writes = 0;
        bool indexed_all_fail_closed = true;
        for (const auto& access : analysis.facts.frame_accesses) {
            if (!access.has_index) {
                continue;
            }
            ++indexed_facts;
            if (access.kind == codegen::FrameAccessKind::Write &&
                access.width_bits == 8) {
                ++indexed_byte_writes;
            }
            if (!access.fail_closed || !access.dynamic_address ||
                access.resolution !=
                    codegen::FrameAccessResolution::DynamicUnresolved ||
                access.has_envelope) {
                indexed_all_fail_closed = false;
            }
        }
        CHECK(indexed_facts != 0);
        CHECK(indexed_byte_writes != 0);
        CHECK(indexed_all_fail_closed);
        std::vector<age::engine::threads::FrameAccessFact> converted;
        std::vector<codegen::FrameAccessFact> unresolved;
        const bool bridge_ok = codegen::frame_plan_accesses_from_facts(
            analysis.facts, &converted, &unresolved);
        CHECK(!bridge_ok);
        bool unresolved_has_indexed = false;
        for (const auto& fact : unresolved) {
            if (fact.has_index && fact.fail_closed) {
                unresolved_has_indexed = true;
            }
        }
        CHECK(unresolved_has_indexed);
        std::printf(
            "[eh-facts-real] unified locals=%zu other_local_missing=%zu "
            "writes_324=%zu writes_318=%zu indexed=%zu byte_writes=%zu "
            "unresolved=%zu bridge_ok=%d\n",
            local_reads, other_local_missing_reads, local_writes_324,
            local_writes_318, indexed_facts, indexed_byte_writes,
            unresolved.size(), bridge_ok ? 1 : 0);
    }

    // Second input: nonnormal-only (the internal gaps derived mechanically
    // from the extent ranges; no handler EA is hardcoded).
    std::vector<EhFactsExclusion> exclusions;
    for (std::size_t i = 0; i + 1 < extent.normal_ranges.size(); ++i) {
        const guest_ea gap_begin = extent.normal_ranges[i].end;
        const guest_ea gap_end = extent.normal_ranges[i + 1].begin;
        if (gap_begin < gap_end) {
            exclusions.push_back(
                {gap_begin, gap_end, EhFactsExclusionKind::Unspecified});
        }
    }
    if (exclusions.empty()) {
        std::printf("[eh-facts-real] no internal gap; nonnormal-only path "
                    "not applicable\n");
    } else {
        codegen::FunctionAnalysisOptions nonnormal_options;
        nonnormal_options.non_normal_ranges =
            std::span<const EhFactsExclusion>(exclusions.data(),
                                              exclusions.size());
        codegen::FunctionAnalysis analysis2;
        Diagnostic diagnostic2;
        const bool ok2 = codegen::analyze_function(
            std::span<const u8>(hull.data(), hull.size()), hull_begin,
            nonnormal_options, &analysis2, &diagnostic2);
        std::printf("[eh-facts-real] nonnormal-only ok=%d code=%s form=%s "
                    "reason=%s\n",
                    ok2 ? 1 : 0, diagnostic2.code.c_str(),
                    diagnostic2.form.value_or("").c_str(),
                    diagnostic2.reason.c_str());
        CHECK(ok2);
        if (!ok2) {
            expect_real_failure(diagnostic2, "real nonnormal-only analyze");
        } else {
            const AbiFacts facts2 = codegen::abi_facts_from_analysis(analysis2);
            CHECK(facts2.eh_region.excluded_ranges.size() == exclusions.size());
            CHECK(facts2.eh_region.normal_code_windows ==
                  extent.normal_ranges);
            CHECK(same_core_abi_facts(facts, facts2));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    test_synthetic();
    if (argc > 1) {
        test_real_asset(argv[1]);
    }
    std::printf("[eh-frame-facts] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
