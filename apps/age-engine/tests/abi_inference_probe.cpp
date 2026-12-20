// Module 02 ABI inference probe (R4a-2a migration).
//
// Exercises the shared generic 02 inference surface only:
//   function / AbiFacts fixture -> abi_evidence_from_facts -> AbiEvidence
//   -> infer_guest_abi with make_shared_cfg_abi_policy / policy data.
//
// Positive cases start from the unified 03 analyze_function path plus the
// pure abi_facts_from_analysis projection, or from hand-built canonical
// AbiFacts for single-precondition negatives. Expected values come from design
// 02 §2.4.2/§2.4.3/§4.1 and src/abi/abi_inference.h, never from the game,
// saves, corpus, or the old emulator. The legacy closed-scope 02 wrappers and
// their old V1/V2/V3 scopes are intentionally not called here; their
// implementations remain until R4b and are retired with the old 03 analyzers.

#include "abi/abi_inference.h"
#include "abi/function_table.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/validator.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace abi = age::engine::abi;
namespace codegen = age::engine::codegen;

using age::engine::AbiId;
using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::ModuleId;
using age::engine::RootKind;
using age::engine::RootOwnerId;
using age::engine::u8;
using age::engine::u16;
using age::engine::u32;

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

constexpr guest_ea kBase = 0x401000;
const char* const kCodeAbiMissing = "gen.abi_missing";

bool same_diagnostic(const Diagnostic& a, const Diagnostic& b) {
    return a.schema_version == b.schema_version && a.phase == b.phase &&
           a.code == b.code && a.severity == b.severity &&
           a.module == b.module && a.fn_ea == b.fn_ea &&
           a.insn_ea == b.insn_ea && a.mnemonic == b.mnemonic &&
           a.form == b.form && a.reason == b.reason &&
           a.candidates == b.candidates &&
           a.report_anchor == b.report_anchor;
}

bool same_abi(const abi::GuestAbi& a, const abi::GuestAbi& b) {
    if (a.id != b.id || a.arg_area_mode != b.arg_area_mode ||
        !(a.this_loc == b.this_loc) || a.this_unused != b.this_unused ||
        a.params_count != b.params_count ||
        a.params.size() != b.params.size() || a.ret.kind != b.ret.kind ||
        a.ret.value_cls != b.ret.value_cls ||
        !(a.ret.regs == b.ret.regs) ||
        a.ret.width_bits != b.ret.width_bits ||
        a.cleanup.owner != b.cleanup.owner ||
        a.cleanup.ret_imm_bytes != b.cleanup.ret_imm_bytes ||
        a.cleanup.unique_ret != b.cleanup.unique_ret ||
        a.cleanup.normal_ret_count != b.cleanup.normal_ret_count ||
        !(a.writes == b.writes)) {
        return false;
    }
    for (std::size_t i = 0; i < a.params.size(); ++i) {
        const abi::GuestParam& pa = a.params[i];
        const abi::GuestParam& pb = b.params[i];
        if (pa.index != pb.index || pa.cls != pb.cls || pa.size != pb.size ||
            !(pa.loc == pb.loc) || pa.is_this != pb.is_this ||
            pa.name_hint != pb.name_hint) {
            return false;
        }
    }
    return true;
}

// An all-non-default ABI used to prove a failed inference leaves *out
// completely untouched and a successful one replaces every field.
abi::GuestAbi sentinel_abi() {
    abi::GuestAbi abi;
    abi.id = 0xDEADBEEFu;
    abi.arg_area_mode = abi::ArgAreaMode::InMemory;
    abi.this_loc.kind = abi::Location::Kind::Reg;
    abi.this_loc.reg = abi::Reg::ECX;
    abi.this_loc.reg_hi = abi::Reg::EDX;
    abi.this_loc.reg_width = 16;
    abi.this_loc.stack_off = 12;
    abi.this_loc.size = 8;
    abi.this_unused = false;
    abi.params_count = 1;

    abi::GuestParam param;
    param.index = 0;
    param.cls = abi::AbiClass::I64;
    param.size = 8;
    param.loc.kind = abi::Location::Kind::Stack;
    param.loc.stack_off = 4;
    param.loc.size = 8;
    param.is_this = true;
    param.name_hint = "sentinel_param";
    abi.params.push_back(param);

    abi.ret.kind = abi::RetKind::I64;
    abi.ret.value_cls = abi::AbiClass::I64;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EDX).with(abi::Reg::EAX);
    abi.ret.width_bits = 64;
    abi.cleanup.owner = abi::CleanupOwner::Unknown;
    abi.cleanup.ret_imm_bytes = 0x1234;
    abi.cleanup.unique_ret = false;
    abi.cleanup.normal_ret_count = 3;
    abi.writes = abi::RegSet::of(abi::Reg::ESI);
    return abi;
}

Diagnostic sentinel_diagnostic() {
    Diagnostic diagnostic;
    diagnostic.schema_version = 99;
    diagnostic.phase = "sentinel.phase";
    diagnostic.code = "sentinel.diagnostic";
    diagnostic.severity = "info";
    diagnostic.module = "sentinel.module";
    diagnostic.fn_ea = 0x11111111u;
    diagnostic.insn_ea = 0x22222222u;
    diagnostic.mnemonic = "sentinel_mnemonic";
    diagnostic.form = "sentinel_form";
    diagnostic.reason = "sentinel reason";
    diagnostic.candidates.push_back("sentinel_candidate");
    diagnostic.report_anchor = "sentinel_anchor";
    return diagnostic;
}

codegen::StackArgRead stack_read(u32 ebp_disp) {
    codegen::StackArgRead read;
    read.address = 0;
    read.width_bits = 32;
    read.written_before_read = false;
    read.byval_copy = false;
    read.object_field = false;
    read.ebp_relative = true;
    read.ebp_disp = ebp_disp;
    return read;
}

codegen::SavedRestored saved_restored(abi::Reg reg, guest_ea save_ea,
                                      guest_ea restore_ea) {
    codegen::SavedRestored saved;
    saved.reg = reg;
    saved.save_ea = save_ea;
    saved.restore_eas.push_back(restore_ea);
    return saved;
}

// Canonical shared facts baseline: known standard EBP frame, empty entry
// live-in, EAX exit write, one plain normal return. `scope` is provenance only
// and is never dispatched on by the generic adapter.
codegen::AbiFacts base_facts() {
    codegen::AbiFacts facts;
    facts.scope = codegen::AbiFactsScope::UnifiedFunction;
    facts.entry_live_in = abi::RegSet{};
    facts.exit_writes = abi::RegSet::of(abi::Reg::EAX);
    codegen::NormalReturn normal_return;
    normal_return.ea = kBase + 0x10;
    normal_return.ret_imm_bytes = 0;
    normal_return.tail_jump = false;
    facts.normal_returns.push_back(normal_return);
    facts.stack_base_model = codegen::StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    return facts;
}

std::span<const u8> code_span(const std::vector<u8>& code) {
    return std::span<const u8>(code.data(), code.size());
}

bool analyze_to_facts(std::initializer_list<u8> bytes, guest_ea ea,
                      codegen::AbiFacts* facts, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    codegen::FunctionAnalysis analysis;
    if (!codegen::analyze_function(code_span(code), ea, &analysis,
                                   diagnostic)) {
        return false;
    }
    *facts = codegen::abi_facts_from_analysis(analysis);
    return true;
}

codegen::AbiFacts analyze_ok(const char* label,
                             std::initializer_list<u8> bytes,
                             guest_ea ea = kBase) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    if (!analyze_to_facts(bytes, ea, &facts, &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_function failed code=%s form=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_ok(const char* label, const codegen::AbiFacts& facts,
                       abi::EcxRole ecx_role = abi::EcxRole::NotAParameter,
                       guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    if (!abi::infer_generic_abi_from_facts(facts, function_ea, ecx_role, &out,
                                           &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: infer_generic_abi_from_facts failed code=%s "
                     "form=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    // Success must not touch *diagnostic.
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

void expect_minimal_abi(const abi::GuestAbi& abi, const abi::RegSet& writes,
                        u16 ret_imm_bytes, abi::CleanupOwner owner) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.this_loc.kind == abi::Location::Kind::None);
    CHECK(abi.this_loc.reg == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_hi == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(abi.this_loc.stack_off == 0);
    CHECK(abi.this_loc.size == 4);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == 0);
    CHECK(abi.params.empty());
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
    CHECK(abi.cleanup.owner == owner);
    CHECK(abi.cleanup.ret_imm_bytes == ret_imm_bytes);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == writes);
}

void expect_i32_eax_return(const abi::GuestAbi& abi) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
}

void expect_stack_param(const abi::GuestParam& param, std::size_t index,
                        u32 stack_off) {
    CHECK(param.index == index);
    CHECK(param.cls == abi::AbiClass::I32);
    CHECK(param.size == 4);
    CHECK(param.loc.kind == abi::Location::Kind::Stack);
    CHECK(param.loc.stack_off == stack_off);
    CHECK(param.loc.size == 4);
    CHECK(param.loc.reg == abi::Reg::NONE);
    CHECK(param.loc.reg_hi == abi::Reg::NONE);
    CHECK(param.loc.reg_width == 32);
    CHECK(!param.is_this);
    CHECK(param.name_hint == nullptr);
}

// Expect a generic failure with the shared diagnostic shape and an untouched
// *out.
Diagnostic expect_infer_failure(const char* label,
                                const codegen::AbiFacts& facts,
                                abi::EcxRole ecx_role,
                                guest_ea function_ea,
                                const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_generic_abi_from_facts(
        facts, function_ea, ecx_role, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected failure, got success\n",
                     label);
        ++g_failures;
        return diagnostic;
    }
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.code == kCodeAbiMissing);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(*diagnostic.fn_ea == function_ea);
    }
    CHECK(!diagnostic.insn_ea.has_value());
    CHECK(!diagnostic.mnemonic.has_value());
    CHECK(diagnostic.form.has_value());
    if (diagnostic.form.has_value()) {
        CHECK(!diagnostic.form->empty());
        if (expected_form != nullptr) {
            if (*diagnostic.form != expected_form) {
                std::fprintf(stderr,
                             "FAIL %s: expected form '%s', got '%s'\n", label,
                             expected_form, diagnostic.form->c_str());
                ++g_failures;
            }
            CHECK(*diagnostic.form == expected_form);
        }
    }
    CHECK(!diagnostic.reason.empty());
    CHECK(same_abi(out, sentinel_abi()));
    return diagnostic;
}

abi::AbiInferenceCheck make_check(abi::AbiInferenceCheck::Kind kind,
                                  std::string reason) {
    abi::AbiInferenceCheck check;
    check.kind = kind;
    check.reason = std::move(reason);
    return check;
}

void use_shared_facts_projection(const codegen::AbiFacts& facts) {
    CHECK(facts.scope == codegen::AbiFactsScope::UnifiedFunction);
    CHECK(facts.stack_base_model == codegen::StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
}

void test_unified_minimal_and_writes() {
    {
        const codegen::AbiFacts facts = analyze_ok(
            "mov eax,7; add eax,8; ret",
            {0x55, 0x8B, 0xEC, 0xB8, 0x07, 0x00, 0x00, 0x00, 0x83, 0xC0,
             0x08, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.stack_arg_reads.empty());
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 12u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        const abi::GuestAbi abi = infer_ok("minimal EBP leaf", facts);
        expect_minimal_abi(abi, abi::RegSet::of(abi::Reg::EAX), 0,
                           abi::CleanupOwner::Caller);
    }
    {
        const codegen::AbiFacts facts = analyze_ok(
            "xor eax,eax; ret", {0x55, 0x8B, 0xEC, 0x31, 0xC0, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        const abi::GuestAbi abi = infer_ok("zeroing idiom", facts);
        expect_minimal_abi(abi, abi::RegSet::of(abi::Reg::EAX), 0,
                           abi::CleanupOwner::Caller);
    }
    {
        // ECX is written by the body, not read on entry: it is an exit write,
        // not a parameter. EDX writes do not imply an I64 return.
        const codegen::AbiFacts facts = analyze_ok(
            "ECX/EDX body writes",
            {0x55, 0x8B, 0xEC, 0xB9, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02,
             0x00, 0x00, 0x00, 0x89, 0xC8, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              abi::RegSet::of(abi::Reg::EAX)
                  .with(abi::Reg::ECX)
                  .with(abi::Reg::EDX));
        const abi::GuestAbi abi = infer_ok("body writes", facts);
        expect_minimal_abi(abi,
                           abi::RegSet::of(abi::Reg::EAX)
                               .with(abi::Reg::ECX)
                               .with(abi::Reg::EDX),
                           0, abi::CleanupOwner::Caller);
        CHECK(abi.ret.kind == abi::RetKind::I32);
        CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(!abi.ret.regs.contains(abi::Reg::EDX));
    }
}

void test_call_result_eax_workaround() {
    {
        // Canonical call-only function: EAX at the normal return is a fully
        // defined call result, so exit_writes stays empty while the generic
        // I32/EAX inference succeeds and ABI writes match canonical facts.
        const codegen::AbiFacts facts = analyze_ok(
            "call-only EAX return",
            {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.exit_writes.mask() == 0);
        CHECK(facts.normal_returns.size() == 1);
        bool saw_eax_call_result = false;
        for (const codegen::ReturnOutputFact& output : facts.return_outputs) {
            if (output.reg != abi::Reg::EAX) {
                continue;
            }
            saw_eax_call_result = true;
            CHECK(output.source == codegen::ReturnSourceKind::CallResult);
            CHECK(output.fully_defined);
        }
        CHECK(saw_eax_call_result);
        const abi::GuestAbi abi = infer_ok("call-only EAX return", facts);
        CHECK(abi.ret.kind == abi::RetKind::I32);
        CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(abi.writes == facts.exit_writes);
        CHECK(!abi.writes.contains(abi::Reg::EAX));
    }
    {
        // A call followed by an explicit EAX overwrite is an ordinary explicit
        // exit write; the workaround must not apply and writes keep EAX.
        const codegen::AbiFacts facts = analyze_ok(
            "call then explicit EAX write",
            {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x07,
             0x00, 0x00, 0x00, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.exit_writes.contains(abi::Reg::EAX));
        const abi::GuestAbi abi = infer_ok("call then explicit EAX write", facts);
        CHECK(abi.ret.kind == abi::RetKind::I32);
        CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(abi.writes == facts.exit_writes);
        CHECK(abi.writes.contains(abi::Reg::EAX));
    }
    {
        // A normal return path without any EAX output disables the workaround.
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet{};
        codegen::NormalReturn second = facts.normal_returns[0];
        second.ea = kBase + 0x20u;
        facts.normal_returns.push_back(second);
        facts.return_outputs.push_back(codegen::ReturnOutputFact{
            facts.normal_returns[0].ea, abi::Reg::EAX,
            codegen::ReturnSourceKind::CallResult, kBase + 0x04u, true});
        expect_infer_failure("partial return path lacks EAX", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_exit_writes");
    }
    {
        // Every normal return has EAX, but one source is explicit rather than
        // a call result: the workaround must not apply.
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet{};
        facts.return_outputs.push_back(codegen::ReturnOutputFact{
            facts.normal_returns[0].ea, abi::Reg::EAX,
            codegen::ReturnSourceKind::Explicit, kBase + 0x04u, true});
        expect_infer_failure("explicit EAX return output", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_exit_writes");
    }
    {
        // No return_outputs facts at all: exit_writes still lacks EAX and the
        // old failure is preserved.
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet{};
        facts.return_outputs.clear();
        expect_infer_failure("no return_outputs", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_exit_writes");
    }
    {
        // Tail-jump allow behavior is unchanged and wins over the call-result
        // workaround: EAX is still added to the inferred writes.
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet{};
        facts.normal_returns[0].tail_jump = true;
        facts.return_outputs.push_back(codegen::ReturnOutputFact{
            facts.normal_returns[0].ea, abi::Reg::EAX,
            codegen::ReturnSourceKind::CallResult, kBase + 0x04u, true});
        expect_infer_failure("tail jump return", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_tail_jump");
        abi::GuestAbi out = sentinel_abi();
        Diagnostic diagnostic = sentinel_diagnostic();
        CHECK(abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRole::NotAParameter, &out, &diagnostic,
            /*allow_tail_jump=*/true));
        CHECK(out.ret.kind == abi::RetKind::I32);
        CHECK(out.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(out.writes.contains(abi::Reg::EAX));
        CHECK(!(out.writes == facts.exit_writes));
        CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    }
}

void test_unified_stack_params_and_cleanup() {
    {
        const codegen::AbiFacts facts = analyze_ok(
            "two contiguous stack args",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x01,
             0xC8, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX));
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 12);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[1].width_bits == 32);
        }
        const abi::GuestAbi abi = infer_ok("two stack params", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.this_loc.kind == abi::Location::Kind::None);
        CHECK(abi.this_unused);
        CHECK(abi.params_count == 2);
        CHECK(abi.params.size() == 2);
        if (abi.params.size() == 2) {
            expect_stack_param(abi.params[0], 0, 0);
            expect_stack_param(abi.params[1], 1, 4);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(abi.cleanup.ret_imm_bytes == 0);
        CHECK(abi.cleanup.unique_ret);
        CHECK(abi.cleanup.normal_ret_count == 1);
        CHECK(abi.writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX));
    }
    {
        const codegen::AbiFacts facts = analyze_ok(
            "two stack args ret 8",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x01,
             0xC8, 0x5D, 0xC2, 0x08, 0x00});
        use_shared_facts_projection(facts);
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ret_imm_bytes == 8);
        }
        const abi::GuestAbi abi = infer_ok("two stack params ret 8", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.params_count == 2);
        if (abi.params.size() == 2) {
            expect_stack_param(abi.params[0], 0, 0);
            expect_stack_param(abi.params[1], 1, 4);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(abi.cleanup.ret_imm_bytes == 8);
        CHECK(abi.cleanup.unique_ret);
        CHECK(abi.cleanup.normal_ret_count == 1);
    }
    {
        // Read-slot holes stay holes; ret imm is checked against the real
        // span (max read end minus the [ebp+8] arg0 offset), not count*4.
        const codegen::AbiFacts facts = analyze_ok(
            "two gapped stack args ret 12",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x10, 0x01,
             0xC8, 0x5D, 0xC2, 0x0C, 0x00});
        use_shared_facts_projection(facts);
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 16);
        }
        const abi::GuestAbi abi = infer_ok("gapped stack args ret 12", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.params_count == 2);
        CHECK(abi.params.size() == 2);
        if (abi.params.size() == 2) {
            expect_stack_param(abi.params[0], 0, 0);
            expect_stack_param(abi.params[1], 1, 8);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(abi.cleanup.ret_imm_bytes == 12);
        CHECK(abi.cleanup.unique_ret);
    }
    {
        // Duplicate read-before-write of the same slot is still one parameter.
        const codegen::AbiFacts facts = analyze_ok(
            "duplicate stack slot read",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x08, 0x01,
             0xC8, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        // The shared analyzer deduplicates identical EBP-relative slot facts.
        CHECK(facts.stack_arg_reads.size() == 1);
        const abi::GuestAbi abi = infer_ok("duplicate stack slot", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.params_count == 1);
        if (abi.params.size() == 1) {
            expect_stack_param(abi.params[0], 0, 0);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    }
    {
        // Generic inference also deduplicates duplicate read-before-write
        // slot facts when called directly with hand-built facts.
        codegen::AbiFacts facts = base_facts();
        facts.stack_arg_reads.push_back(stack_read(8));
        facts.stack_arg_reads.push_back(stack_read(8));
        const abi::GuestAbi abi = infer_ok("hand-built duplicate slot", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.params_count == 1);
        if (abi.params.size() == 1) {
            expect_stack_param(abi.params[0], 0, 0);
        }
    }
    {
        // stdcall-shaped copy: two stack args, one general read, one general
        // write, plain ret 8 -> Callee cleanup 8. Memory/flags facts do not
        // alter the inferred interface.
        const codegen::AbiFacts facts = analyze_ok(
            "stdcall copy",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B,
             0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x08, 0x00});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.stack_arg_reads.size() == 2);
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ret_imm_bytes == 8);
        }
        const abi::GuestAbi abi = infer_ok("stdcall copy", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.params_count == 2);
        if (abi.params.size() == 2) {
            expect_stack_param(abi.params[0], 0, 0);
            expect_stack_param(abi.params[1], 1, 4);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(abi.cleanup.ret_imm_bytes == 8);
        CHECK(abi.cleanup.unique_ret);
        CHECK(abi.cleanup.normal_ret_count == 1);
        CHECK(abi.writes == (abi::RegSet::of(abi::Reg::EAX)
                                 .with(abi::Reg::ECX)
                                 .with(abi::Reg::EDX)));
    }
}

void test_ecx_roles() {
    {
        // Single Register ECX parameter on a standard EBP frame.
        const codegen::AbiFacts facts =
            analyze_ok("mov eax,ecx", {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        const abi::GuestAbi abi =
            infer_ok("register ECX parameter", facts,
                     abi::EcxRole::RegisterParameter);
        expect_i32_eax_return(abi);
        CHECK(abi.this_loc.kind == abi::Location::Kind::None);
        CHECK(!abi.this_unused);
        CHECK(abi.params_count == 1);
        CHECK(abi.params.size() == 1);
        if (abi.params.size() == 1) {
            CHECK(abi.params[0].index == 0);
            CHECK(abi.params[0].cls == abi::AbiClass::I32);
            CHECK(abi.params[0].size == 4);
            CHECK(abi.params[0].loc.kind == abi::Location::Kind::Reg);
            CHECK(abi.params[0].loc.reg == abi::Reg::ECX);
            CHECK(abi.params[0].loc.reg_width == 32);
            CHECK(!abi.params[0].is_this);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(abi.writes == abi::RegSet::of(abi::Reg::EAX));
    }
    {
        // ECX this + two stack parameters, ret 8 -> Callee cleanup 8.
        const codegen::AbiFacts facts = analyze_ok(
            "thiscall this + two stack args",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89,
             0x81, 0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00,
             0x00, 0x5D, 0xC2, 0x08, 0x00});
        use_shared_facts_projection(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));
        CHECK(facts.stack_arg_reads.size() == 2);
        const abi::GuestAbi abi =
            infer_ok("thiscall ECX + stack params", facts,
                     abi::EcxRole::ThisParameter);
        expect_i32_eax_return(abi);
        CHECK(abi.this_loc.kind == abi::Location::Kind::Reg);
        CHECK(abi.this_loc.reg == abi::Reg::ECX);
        CHECK(abi.this_loc.reg_width == 32);
        CHECK(!abi.this_unused);
        CHECK(abi.params_count == 3);
        CHECK(abi.params.size() == 3);
        if (abi.params.size() == 3) {
            CHECK(abi.params[0].index == 0);
            CHECK(abi.params[0].cls == abi::AbiClass::I32);
            CHECK(abi.params[0].size == 4);
            CHECK(abi.params[0].loc.kind == abi::Location::Kind::Reg);
            CHECK(abi.params[0].loc.reg == abi::Reg::ECX);
            CHECK(abi.params[0].loc.reg_width == 32);
            CHECK(abi.params[0].is_this);
            expect_stack_param(abi.params[1], 1, 0);
            expect_stack_param(abi.params[2], 2, 4);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(abi.cleanup.ret_imm_bytes == 8);
        CHECK(abi.cleanup.unique_ret);
        CHECK(abi.cleanup.normal_ret_count == 1);
        CHECK(abi.writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));
    }
    {
        // No ECX parameter role: the same ECX-live-in facts must fail closed.
        const codegen::AbiFacts facts =
            analyze_ok("mov eax,ecx", {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3});
        expect_infer_failure("ECX live-in with NotAParameter", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_entry_live_in");
    }
}

void test_fixed_byte_stack_arg_destructor() {
    // `test byte [ebp+8],1` names the 4-byte stack argument slot; the
    // deleting-destructor ABI (this=ECX, L=4, callee ret 4) attaches.
    const codegen::AbiFacts facts = analyze_ok(
        "byte stack arg destructor",
        {0x55, 0x8B, 0xEC, 0xF6, 0x45, 0x08, 0x01, 0x8B, 0xC1, 0x5D, 0xC2,
         0x04, 0x00});
    use_shared_facts_projection(facts);
    CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
    CHECK(facts.stack_arg_reads.size() == 1);
    if (facts.stack_arg_reads.size() == 1) {
        const codegen::StackArgRead& read = facts.stack_arg_reads[0];
        CHECK(read.ebp_relative);
        CHECK(read.ebp_disp == 8u);
        CHECK(read.width_bits == 32);
        CHECK(!read.written_before_read);
    }
    CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    const abi::GuestAbi abi =
        infer_ok("byte stack arg destructor", facts,
                 abi::EcxRole::ThisParameter);
    expect_i32_eax_return(abi);
    CHECK(abi.this_loc.kind == abi::Location::Kind::Reg);
    CHECK(abi.this_loc.reg == abi::Reg::ECX);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(!abi.this_unused);
    CHECK(abi.params_count == 2);
    CHECK(abi.params.size() == 2);
    if (abi.params.size() == 2) {
        const abi::GuestParam& this_param = abi.params[0];
        CHECK(this_param.index == 0);
        CHECK(this_param.is_this);
        CHECK(this_param.loc.kind == abi::Location::Kind::Reg);
        CHECK(this_param.loc.reg == abi::Reg::ECX);
        expect_stack_param(abi.params[1], 1, 0);
    }
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(abi.cleanup.ret_imm_bytes == 4);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == facts.exit_writes);
}

void test_multiple_returns_and_saved_restored() {
    const codegen::AbiFacts facts = analyze_ok(
        "three stack args, two returns, ESI/EDI saved",
        {0x55, 0x8B, 0xEC, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
         0x8B, 0x55, 0x10, 0x39, 0xC8, 0x74, 0x04, 0x5F, 0x5E, 0x5D, 0xC3,
         0xB8, 0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3});
    use_shared_facts_projection(facts);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes ==
          abi::RegSet::of(abi::Reg::EAX)
              .with(abi::Reg::ECX)
              .with(abi::Reg::EDX));
    CHECK(facts.stack_arg_reads.size() == 3);
    CHECK(facts.normal_returns.size() == 2);
    if (facts.normal_returns.size() == 2) {
        CHECK(!facts.normal_returns[0].tail_jump);
        CHECK(!facts.normal_returns[1].tail_jump);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
        CHECK(facts.normal_returns[1].ret_imm_bytes == 0);
    }
    CHECK(facts.saved_restored.size() == 2);
    if (facts.saved_restored.size() == 2) {
        CHECK(facts.saved_restored[0].reg == abi::Reg::ESI);
        CHECK(facts.saved_restored[1].reg == abi::Reg::EDI);
    }
    const abi::GuestAbi abi = infer_ok("multiple returns", facts);
    expect_i32_eax_return(abi);
    CHECK(abi.params_count == 3);
    CHECK(abi.params.size() == 3);
    if (abi.params.size() == 3) {
        expect_stack_param(abi.params[0], 0, 0);
        expect_stack_param(abi.params[1], 1, 4);
        expect_stack_param(abi.params[2], 2, 8);
    }
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 2);
    CHECK(abi.writes == (abi::RegSet::of(abi::Reg::EAX)
                             .with(abi::Reg::ECX)
                             .with(abi::Reg::EDX)));

    // The shared saved/restored policy accepts the full EBX/ESI/EDI set.
    {
        codegen::AbiFacts saved = base_facts();
        saved.stack_arg_reads.push_back(stack_read(8));
        saved.saved_restored = {
            saved_restored(abi::Reg::EBX, kBase + 1, kBase + 0x0D),
            saved_restored(abi::Reg::ESI, kBase + 2, kBase + 0x0E),
            saved_restored(abi::Reg::EDI, kBase + 3, kBase + 0x0F),
        };
        const abi::GuestAbi saved_abi =
            infer_ok("EBX/ESI/EDI saved and restored", saved);
        expect_i32_eax_return(saved_abi);
        CHECK(saved_abi.params_count == 1);
        CHECK(saved_abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(saved_abi.writes == abi::RegSet::of(abi::Reg::EAX));
    }
}

void test_facts_auto_role() {
    {
        // Empty entry live-in -> NotAParameter.
        const codegen::AbiFacts facts = base_facts();
        abi::EcxRole role = abi::EcxRole::ThisParameter;
        Diagnostic diagnostic;
        CHECK(abi::select_ecx_role_from_facts(facts, kBase, &role,
                                              &diagnostic));
        CHECK(role == abi::EcxRole::NotAParameter);
        abi::GuestAbi out = sentinel_abi();
        Diagnostic auto_diagnostic;
        CHECK(abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRolePolicy::AutoFromFacts,
            abi::EcxRole::RegisterParameter, &out, &auto_diagnostic));
        CHECK(out.params_count == 0);
        CHECK(out.this_unused);
    }
    {
        // {ECX} -> ThisParameter (not RegisterParameter).
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::ECX);
        abi::EcxRole role = abi::EcxRole::NotAParameter;
        Diagnostic diagnostic;
        CHECK(abi::select_ecx_role_from_facts(facts, kBase, &role,
                                              &diagnostic));
        CHECK(role == abi::EcxRole::ThisParameter);
        abi::GuestAbi out = sentinel_abi();
        Diagnostic auto_diagnostic;
        CHECK(abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRolePolicy::AutoFromFacts,
            abi::EcxRole::RegisterParameter, &out, &auto_diagnostic));
        CHECK(out.params_count == 1);
        if (out.params_count == 1) {
            CHECK(out.params[0].loc.kind == abi::Location::Kind::Reg);
            CHECK(out.params[0].loc.reg == abi::Reg::ECX);
            CHECK(out.params[0].is_this);
        }
        CHECK(out.this_loc.kind == abi::Location::Kind::Reg);
        CHECK(out.this_loc.reg == abi::Reg::ECX);
        CHECK(!out.this_unused);
        // Explicit fixed RegisterParameter is preserved and yields the
        // non-this single-ECX shape.
        abi::GuestAbi fixed = sentinel_abi();
        Diagnostic fixed_diagnostic;
        CHECK(abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRolePolicy::Fixed,
            abi::EcxRole::RegisterParameter, &fixed, &fixed_diagnostic));
        CHECK(fixed.params_count == 1);
        if (fixed.params_count == 1) {
            CHECK(!fixed.params[0].is_this);
        }
        CHECK(fixed.this_loc.kind == abi::Location::Kind::None);
    }
    {
        // Any other non-empty entry live-in set fails facts_ecx_role, and
        // *out stays sentinel.
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in =
            abi::RegSet::of(abi::Reg::ECX).with(abi::Reg::EDX);
        abi::EcxRole role = abi::EcxRole::NotAParameter;
        Diagnostic diagnostic;
        CHECK(!abi::select_ecx_role_from_facts(facts, kBase, &role,
                                               &diagnostic));
        CHECK(role == abi::EcxRole::NotAParameter);
        CHECK(diagnostic.code == kCodeAbiMissing);
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "facts_ecx_role");
        CHECK(diagnostic.fn_ea.has_value() && *diagnostic.fn_ea == kBase);
        abi::GuestAbi out = sentinel_abi();
        Diagnostic auto_diagnostic;
        CHECK(!abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRolePolicy::AutoFromFacts,
            abi::EcxRole::NotAParameter, &out, &auto_diagnostic));
        CHECK(auto_diagnostic.code == kCodeAbiMissing);
        CHECK(auto_diagnostic.form.has_value() &&
              auto_diagnostic.form.value() == "facts_ecx_role");
        CHECK(same_abi(out, sentinel_abi()));
        // The explicit ThisParameter fixed policy still fails on the same
        // facts with facts_entry_live_in.
        expect_infer_failure("thiscall extra live-in", facts,
                             abi::EcxRole::ThisParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        // NoStackAccess is accepted by the F2a shared policy, but
        // stack_arg_reads still require EbpFrame.
        codegen::AbiFacts facts = base_facts();
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        const abi::GuestAbi abi = infer_ok("no-stack facts", facts);
        expect_i32_eax_return(abi);
        CHECK(abi.params_count == 0);
        CHECK(abi.this_unused);
        facts.stack_arg_reads.push_back(stack_read(8));
        expect_infer_failure("no-stack with stack arg read", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_base_model");
    }
}

void test_shared_policy_negative_cases() {
    {
        codegen::AbiFacts facts = base_facts();
        facts.frame_unknown = true;
        expect_infer_failure("frame unknown", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        expect_infer_failure("stack base unknown", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_base_model");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_failure("entry live-in EAX", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_failure("entry live-in EDX", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in =
            abi::RegSet::of(abi::Reg::EBX)
                .with(abi::Reg::ESI)
                .with(abi::Reg::EDI)
                .with(abi::Reg::EBP);
        expect_infer_failure("entry live-in callee-saved", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::ST0).with(
            abi::Reg::XMM0);
        expect_infer_failure("entry live-in ST0/XMM0", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::ECX).with(
            abi::Reg::EDX);
        expect_infer_failure("thiscall extra live-in", facts,
                             abi::EcxRole::ThisParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_failure("register param wrong live-in", facts,
                             abi::EcxRole::RegisterParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        expect_infer_failure("register param empty live-in", facts,
                             abi::EcxRole::RegisterParameter, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_failure("arg address taken", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read = stack_read(8);
        read.ebp_relative = false;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("non-EBP stack arg read", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read = stack_read(8);
        read.byval_copy = true;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("byval stack arg read", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read = stack_read(8);
        read.object_field = true;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("object-field stack arg read", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read = stack_read(8);
        read.width_bits = 8;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("8-bit stack arg read", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read = stack_read(8);
        read.width_bits = 16;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("16-bit stack arg read", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read = stack_read(8);
        read.written_before_read = true;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("written-before-read stack arg", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_arg_reads.push_back(stack_read(4));
        expect_infer_failure("stack arg below [ebp+8]", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns.clear();
        expect_infer_failure("no normal returns", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns[0].tail_jump = true;
        expect_infer_failure("tail jump return", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_tail_jump");
        abi::GuestAbi out;
        Diagnostic diagnostic;
        CHECK(abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRole::NotAParameter, &out, &diagnostic,
            /*allow_tail_jump=*/true));
        CHECK(out.ret.kind == abi::RetKind::I32);
        CHECK(out.ret.regs.contains(abi::Reg::EAX));
        CHECK(out.writes.contains(abi::Reg::EAX));
        CHECK(out.cleanup.normal_ret_count == 1);
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns.push_back(facts.normal_returns[0]);
        facts.normal_returns[1].ret_imm_bytes = 4;
        expect_infer_failure("conflicting ret imm values", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_arg_reads.push_back(stack_read(8));
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_failure("ret imm above 4-byte span", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_arg_reads.push_back(stack_read(8));
        facts.stack_arg_reads.push_back(stack_read(16));
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_failure("old-style compacted ret imm for gapped args",
                             facts, abi::EcxRole::NotAParameter, kBase,
                             "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns[0].ret_imm_bytes = 4;
        expect_infer_failure("ret imm with no stack args", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet::of(abi::Reg::ECX);
        expect_infer_failure("exit lacks EAX", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet{};
        expect_infer_failure("exit writes empty", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.saved_restored.push_back(
            saved_restored(abi::Reg::EDX, kBase + 1, kBase + 5));
        expect_infer_failure("saved register outside EBX/ESI/EDI", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.saved_restored.push_back(saved_restored(abi::Reg::EBX,
                                                      kBase + 1, kBase + 5));
        facts.saved_restored[0].restore_eas.clear();
        expect_infer_failure("saved register with no restore", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet::of(abi::Reg::EAX).with(
            abi::Reg::ESI);
        facts.saved_restored.push_back(
            saved_restored(abi::Reg::ESI, kBase + 1, kBase + 5));
        expect_infer_failure("saved register in exit writes", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.saved_restored.push_back(
            saved_restored(abi::Reg::EBX, kBase + 1, kBase + 5));
        facts.saved_restored.push_back(
            saved_restored(abi::Reg::EBX, kBase + 2, kBase + 6));
        expect_infer_failure("duplicate saved register", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.saved_restored.push_back(
            saved_restored(abi::Reg::NONE, kBase + 1, kBase + 5));
        expect_infer_failure("saved register NONE", facts,
                             abi::EcxRole::NotAParameter, kBase,
                             "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = base_facts();
        expect_infer_failure("function_ea zero", facts,
                             abi::EcxRole::NotAParameter, 0, "function_ea");
    }
}

void test_out_null_and_diagnostic_contracts() {
    {
        // Null out is rejected defensively; the diagnostic still names fn_ea.
        const codegen::AbiFacts facts = base_facts();
        Diagnostic diagnostic = sentinel_diagnostic();
        CHECK(!abi::infer_generic_abi_from_facts(
            facts, 0x401234, abi::EcxRole::NotAParameter, nullptr,
            &diagnostic));
        CHECK(diagnostic.schema_version == 1);
        CHECK(diagnostic.phase == "analyze");
        CHECK(diagnostic.code == kCodeAbiMissing);
        CHECK(diagnostic.severity == "error");
        CHECK(diagnostic.fn_ea.has_value());
        if (diagnostic.fn_ea.has_value()) {
            CHECK(*diagnostic.fn_ea == 0x401234);
        }
        CHECK(diagnostic.form.has_value());
        if (diagnostic.form.has_value()) {
            CHECK(*diagnostic.form == "abi_result");
        }
        CHECK(!diagnostic.reason.empty());
    }
    {
        // Null out and null diagnostic must not crash.
        const codegen::AbiFacts facts = base_facts();
        CHECK(!abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRole::NotAParameter, nullptr, nullptr));
    }
    {
        // Failure with a null diagnostic still leaves *out untouched.
        codegen::AbiFacts facts = base_facts();
        facts.frame_unknown = true;
        abi::GuestAbi out = sentinel_abi();
        CHECK(!abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRole::NotAParameter, &out, nullptr));
        CHECK(same_abi(out, sentinel_abi()));
    }
    {
        // Success with a null diagnostic works and still fills *out.
        const codegen::AbiFacts facts = base_facts();
        abi::GuestAbi out = sentinel_abi();
        CHECK(abi::infer_generic_abi_from_facts(
            facts, kBase, abi::EcxRole::NotAParameter, &out, nullptr));
        expect_minimal_abi(out, abi::RegSet::of(abi::Reg::EAX), 0,
                           abi::CleanupOwner::Caller);
    }
    {
        // Non-zero function EA values are diagnostic identity only and do not
        // change the inferred ABI.
        const codegen::AbiFacts facts = base_facts();
        abi::GuestAbi out_a = sentinel_abi();
        abi::GuestAbi out_b = sentinel_abi();
        Diagnostic diag_a = sentinel_diagnostic();
        Diagnostic diag_b = sentinel_diagnostic();
        CHECK(abi::infer_generic_abi_from_facts(
            facts, 0x401000, abi::EcxRole::NotAParameter, &out_a, &diag_a));
        CHECK(abi::infer_generic_abi_from_facts(
            facts, 0x40ABCD, abi::EcxRole::NotAParameter, &out_b, &diag_b));
        CHECK(same_diagnostic(diag_a, sentinel_diagnostic()));
        CHECK(same_diagnostic(diag_b, sentinel_diagnostic()));
        CHECK(same_abi(out_a, out_b));
        CHECK(out_b.id == abi::kUnknownAbi);
    }
    {
        // Failure diagnostics keep the caller's fn_ea and stable shape.
        codegen::AbiFacts facts = base_facts();
        facts.frame_unknown = true;
        abi::GuestAbi out_a = sentinel_abi();
        abi::GuestAbi out_b = sentinel_abi();
        Diagnostic diag_a;
        Diagnostic diag_b;
        CHECK(!abi::infer_generic_abi_from_facts(
            facts, 0x401000, abi::EcxRole::NotAParameter, &out_a, &diag_a));
        CHECK(!abi::infer_generic_abi_from_facts(
            facts, 0x40ABCD, abi::EcxRole::NotAParameter, &out_b, &diag_b));
        CHECK(diag_a.code == diag_b.code);
        CHECK(diag_a.phase == diag_b.phase);
        CHECK(diag_a.reason == diag_b.reason);
        CHECK(diag_a.form == diag_b.form);
        CHECK(diag_a.fn_ea.has_value());
        CHECK(diag_b.fn_ea.has_value());
        if (diag_a.fn_ea.has_value()) {
            CHECK(*diag_a.fn_ea == 0x401000);
        }
        if (diag_b.fn_ea.has_value()) {
            CHECK(*diag_b.fn_ea == 0x40ABCD);
        }
        CHECK(same_abi(out_a, sentinel_abi()));
        CHECK(same_abi(out_b, sentinel_abi()));
    }
}

void test_abi_evidence_mapping_and_non_abi_facts() {
    codegen::AbiFacts facts = base_facts();
    facts.stack_arg_reads.push_back(stack_read(8));
    facts.arg_address_taken.push_back(kBase + 8);
    facts.saved_restored.push_back(
        saved_restored(abi::Reg::EBX, kBase + 1, kBase + 5));
    codegen::MemoryRead read;
    read.ea = kBase + 3;
    read.base = abi::Reg::EBX;
    read.disp = 0x10;
    read.width_bits = 32;
    facts.memory_reads.push_back(read);
    codegen::MemoryWrite write;
    write.ea = kBase + 4;
    write.base = abi::Reg::EBX;
    write.disp = 0x20;
    write.width_bits = 32;
    facts.memory_writes.push_back(write);
    facts.flags_read = 0x3;
    codegen::CallSiteFact call;
    call.ea = kBase + 6;
    call.kind = codegen::CallTargetKind::Direct;
    call.target_ea = kBase + 0x100;
    call.caller_saved_writes = abi::RegSet::of(abi::Reg::EAX)
                                   .with(abi::Reg::ECX)
                                   .with(abi::Reg::EDX);
    facts.call_sites.push_back(call);

    const abi::AbiEvidence evidence = abi::abi_evidence_from_facts(facts);
    CHECK(evidence.stack_base_model == facts.stack_base_model);
    CHECK(evidence.frame_known == !facts.frame_unknown);
    CHECK(evidence.entry_live_in == facts.entry_live_in);
    CHECK(evidence.exit_writes == facts.exit_writes);
    CHECK(evidence.normal_returns == facts.normal_returns);
    CHECK(evidence.stack_arg_reads == facts.stack_arg_reads);
    CHECK(evidence.arg_address_taken == facts.arg_address_taken);
    CHECK(evidence.saved_restored == facts.saved_restored);
    CHECK(evidence.memory_reads == facts.memory_reads);
    CHECK(evidence.memory_writes == facts.memory_writes);
    CHECK(evidence.flags_read == facts.flags_read);
    // Call-site clobbers are not ABI evidence and are never merged into
    // exit_writes by the facts -> evidence mapping.
    CHECK(evidence.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    CHECK(!evidence.exit_writes.contains(abi::Reg::ECX));
    CHECK(!evidence.exit_writes.contains(abi::Reg::EDX));

    // Memory/flags/call/frame-local/return-output facts are body facts, not
    // ABI inputs: the same interface facts with and without them infer the
    // same GuestAbi, and writes stay exit_writes only.
    codegen::AbiFacts with_body = base_facts();
    with_body.stack_arg_reads.push_back(stack_read(8));
    with_body.memory_reads = facts.memory_reads;
    with_body.memory_writes = facts.memory_writes;
    with_body.flags_read = facts.flags_read;
    with_body.call_sites = facts.call_sites;
    codegen::AbiFacts without_body = base_facts();
    without_body.stack_arg_reads.push_back(stack_read(8));
    const abi::GuestAbi a = infer_ok("body facts ignored", with_body);
    const abi::GuestAbi b = infer_ok("body facts baseline", without_body);
    CHECK(same_abi(a, b));
    CHECK(a.writes == abi::RegSet::of(abi::Reg::EAX));
    CHECK(a.params_count == 1);
}

void test_direct_infer_guest_abi() {
    {
        const abi::AbiEvidence evidence =
            abi::abi_evidence_from_facts(base_facts());
        const abi::AbiInferencePolicy policy =
            abi::make_shared_cfg_abi_policy(abi::EcxRole::NotAParameter);
        // Null out is rejected defensively.
        abi::AbiInferenceError error;
        CHECK(!abi::infer_guest_abi(evidence, policy, nullptr, &error));
        CHECK(error.form == "abi_result");
        CHECK(!error.reason.empty());
        // Success leaves *error untouched.
        abi::AbiInferenceError untouched{"sentinel.form", "sentinel.reason"};
        abi::GuestAbi out = sentinel_abi();
        CHECK(abi::infer_guest_abi(evidence, policy, &out, &untouched));
        CHECK(untouched.form == "sentinel.form");
        CHECK(untouched.reason == "sentinel.reason");
        expect_minimal_abi(out, abi::RegSet::of(abi::Reg::EAX), 0,
                           abi::CleanupOwner::Caller);
        // A null error still returns false and leaves *out untouched.
        codegen::AbiFacts bad = base_facts();
        bad.frame_unknown = true;
        const abi::AbiEvidence bad_evidence = abi::abi_evidence_from_facts(bad);
        abi::GuestAbi bad_out = sentinel_abi();
        CHECK(!abi::infer_guest_abi(bad_evidence, policy, &bad_out, nullptr));
        CHECK(same_abi(bad_out, sentinel_abi()));
    }
    {
        // Generic return stamping: F64/ST0 policy over shared facts. This is
        // a policy-level test, not a claim that the shared product policy
        // infers FP today.
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes =
            abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ST0);
        facts.stack_arg_reads.push_back(stack_read(8));
        const abi::AbiEvidence evidence = abi::abi_evidence_from_facts(facts);
        abi::AbiInferencePolicy policy =
            abi::make_shared_cfg_abi_policy(abi::EcxRole::NotAParameter);
        policy.ret.kind = abi::RetKind::F64;
        policy.ret.value_cls = abi::AbiClass::F64;
        policy.ret.regs = abi::RegSet::of(abi::Reg::ST0);
        policy.ret.width_bits = 64;
        policy.checks.push_back(make_check(
            abi::AbiInferenceCheck::Kind::ExitWritesContains,
            "F64/ST0 policy requires ST0 in exit_writes"));
        policy.checks.back().regs = abi::RegSet::of(abi::Reg::ST0);
        policy.checks.push_back(make_check(
            abi::AbiInferenceCheck::Kind::ExitWritesAllowedMask,
            "F64/ST0 policy allows only EAX/ECX/EDX/ST0 writes"));
        policy.checks.back().regs =
            abi::RegSet::of(abi::Reg::EAX)
                .with(abi::Reg::ECX)
                .with(abi::Reg::EDX)
                .with(abi::Reg::ST0);
        policy.checks.push_back(make_check(
            abi::AbiInferenceCheck::Kind::SavedRestoredEmpty,
            "F64/ST0 policy has no saved/restored callee-saved registers"));
        abi::GuestAbi abi;
        abi::AbiInferenceError error;
        CHECK(abi::infer_guest_abi(evidence, policy, &abi, &error));
        CHECK(abi.id == abi::kUnknownAbi);
        CHECK(abi.ret.kind == abi::RetKind::F64);
        CHECK(abi.ret.value_cls == abi::AbiClass::F64);
        CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::ST0));
        CHECK(abi.ret.width_bits == 64);
        CHECK(abi.params_count == 1);
        if (abi.params.size() == 1) {
            expect_stack_param(abi.params[0], 0, 0);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(abi.writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ST0));

        // Missing ST0 fails the F64 policy's explicit exit-write contract.
        codegen::AbiFacts missing_st0 = facts;
        missing_st0.exit_writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::AbiEvidence missing_evidence =
            abi::abi_evidence_from_facts(missing_st0);
        abi::GuestAbi untouched = sentinel_abi();
        CHECK(!abi::infer_guest_abi(missing_evidence, policy, &untouched,
                                    &error));
        CHECK(error.form == "facts_exit_writes");
        CHECK(!error.reason.empty());
        CHECK(same_abi(untouched, sentinel_abi()));
    }
    {
        // Generic return stamping: I64/EDX:EAX policy over shared facts.
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes =
            abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        facts.stack_arg_reads.push_back(stack_read(8));
        facts.saved_restored = {
            saved_restored(abi::Reg::ESI, kBase + 1, kBase + 0x0D),
            saved_restored(abi::Reg::EDI, kBase + 2, kBase + 0x0E),
        };
        const abi::AbiEvidence evidence = abi::abi_evidence_from_facts(facts);
        abi::AbiInferencePolicy policy =
            abi::make_shared_cfg_abi_policy(abi::EcxRole::NotAParameter);
        policy.ret.kind = abi::RetKind::I64;
        policy.ret.value_cls = abi::AbiClass::I64;
        policy.ret.regs =
            abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        policy.ret.width_bits = 64;
        policy.checks.push_back(make_check(
            abi::AbiInferenceCheck::Kind::ExitWritesContains,
            "I64 policy requires EDX in exit_writes"));
        policy.checks.back().regs = abi::RegSet::of(abi::Reg::EDX);
        abi::GuestAbi abi;
        abi::AbiInferenceError error;
        CHECK(abi::infer_guest_abi(evidence, policy, &abi, &error));
        CHECK(abi.ret.kind == abi::RetKind::I64);
        CHECK(abi.ret.value_cls == abi::AbiClass::I64);
        CHECK(abi.ret.regs ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));
        CHECK(abi.ret.width_bits == 64);
        CHECK(abi.params_count == 1);
        if (abi.params.size() == 1) {
            expect_stack_param(abi.params[0], 0, 0);
        }
        CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(abi.writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));

        // Missing EDX fails the I64 policy's explicit exit-write contract.
        codegen::AbiFacts missing_edx = facts;
        missing_edx.exit_writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::AbiEvidence missing_evidence =
            abi::abi_evidence_from_facts(missing_edx);
        abi::GuestAbi untouched = sentinel_abi();
        CHECK(!abi::infer_guest_abi(missing_evidence, policy, &untouched,
                                    &error));
        CHECK(error.form == "facts_exit_writes");
        CHECK(same_abi(untouched, sentinel_abi()));
    }
}

void test_function_table_insert() {
    const codegen::AbiFacts facts = analyze_ok(
        "mov eax,7; add eax,8; ret",
        {0x55, 0x8B, 0xEC, 0xB8, 0x07, 0x00, 0x00, 0x00, 0x83, 0xC0,
         0x08, 0x5D, 0xC3});
    abi::GuestAbi inferred = sentinel_abi();
    Diagnostic infer_diagnostic = sentinel_diagnostic();
    CHECK(abi::infer_generic_abi_from_facts(
        facts, kBase, abi::EcxRole::NotAParameter, &inferred,
        &infer_diagnostic));
    CHECK(same_diagnostic(infer_diagnostic, sentinel_diagnostic()));
    CHECK(inferred.id == abi::kUnknownAbi);
    expect_minimal_abi(inferred, abi::RegSet::of(abi::Reg::EAX), 0,
                       abi::CleanupOwner::Caller);

    constexpr ModuleId kModule = 2;
    constexpr RootOwnerId kOwner = 5;
    ModuleFnDesc desc{};
    desc.ea = kBase;
    desc.module_id = kModule;
    desc.root_kind = RootKind::Entry;
    desc.export_name = nullptr;
    desc.ordinal = 0;
    desc.has_ordinal = false;
    desc.owner = kOwner;
    desc.rva = 0x1000;

    abi::CodeRange range;
    range.begin = kBase;
    range.end = kBase + 13u;
    range.module = kModule;
    range.role = abi::RangeRole::NormalBody;

    abi::FunctionTable table;
    std::string error;
    CHECK(table.insert(desc, inferred, range, &error));
    CHECK(error.empty());
    // insert stores a copy and must not mutate the caller's GuestAbi id.
    CHECK(inferred.id == abi::kUnknownAbi);

    const abi::FunctionEntry* entry = table.find_by_ea(kBase);
    CHECK(entry != nullptr);
    if (entry != nullptr) {
        CHECK(entry->id != abi::kInvalidFnId);
        CHECK(entry->abi_id != abi::kUnknownAbi);
        CHECK(entry->abi.id == entry->abi_id);
        CHECK(entry->abi.arg_area_mode == abi::ArgAreaMode::Direct);
        CHECK(entry->abi.params_count == 0);
        CHECK(entry->abi.params.empty());
        CHECK(entry->abi.ret.kind == abi::RetKind::I32);
        CHECK(entry->abi.ret.value_cls == abi::AbiClass::I32);
        CHECK(entry->abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(entry->abi.ret.width_bits == 32);
        CHECK(entry->abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(entry->abi.cleanup.ret_imm_bytes == 0);
        CHECK(entry->abi.cleanup.unique_ret);
        CHECK(entry->abi.cleanup.normal_ret_count == 1);
        CHECK(entry->abi.writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(entry->this_unused);
        CHECK(entry->abi.this_unused);
    }
    // Pointers into the table are valid only until the next successful insert,
    // so capture the allocated ids before inserting the second root.
    const auto first_id = entry != nullptr ? entry->id : abi::kInvalidFnId;
    const auto first_abi_id =
        entry != nullptr ? entry->abi_id : abi::kUnknownAbi;

    // A second root with the same inferred shape shares the AbiId.
    ModuleFnDesc desc2 = desc;
    desc2.ea = kBase + 0x100;
    desc2.rva = 0x1100;
    abi::CodeRange range2 = range;
    range2.begin = desc2.ea;
    range2.end = desc2.ea + 13u;

    abi::GuestAbi inferred2 = sentinel_abi();
    Diagnostic diag2 = sentinel_diagnostic();
    CHECK(abi::infer_generic_abi_from_facts(
        facts, desc2.ea, abi::EcxRole::NotAParameter, &inferred2, &diag2));
    CHECK(table.insert(desc2, inferred2, range2, &error));
    CHECK(error.empty());
    const abi::FunctionEntry* entry2 = table.find_by_ea(desc2.ea);
    CHECK(entry2 != nullptr);
    CHECK(first_id != abi::kInvalidFnId);
    CHECK(first_abi_id != abi::kUnknownAbi);
    if (entry2 != nullptr) {
        CHECK(entry2->abi_id == first_abi_id);
        CHECK(entry2->id != first_id);
        CHECK(entry2->abi.id == entry2->abi_id);
    }
}

void test_mul_setcc_facts_abi() {
    // push ebp; mov ebp,esp; mov eax,1; mov edx,2; mul edx; seto cl;
    // pop ebp; ret
    const codegen::AbiFacts facts = analyze_ok(
        "mul edx; seto cl",
        {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
         0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90, 0xC1, 0x5D, 0xC3});
    use_shared_facts_projection(facts);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes ==
          abi::RegSet::of(abi::Reg::EAX)
              .with(abi::Reg::ECX)
              .with(abi::Reg::EDX));
    CHECK((facts.flags_read & codegen::kFlagOf) != 0);
    CHECK(facts.stack_arg_reads.empty());
    CHECK(facts.normal_returns.size() == 1);
    const abi::GuestAbi abi = infer_ok("mul/setcc exit writes", facts);
    expect_minimal_abi(abi,
                       abi::RegSet::of(abi::Reg::EAX)
                           .with(abi::Reg::ECX)
                           .with(abi::Reg::EDX),
                       0, abi::CleanupOwner::Caller);
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.writes == facts.exit_writes);
}

void test_cdq_idiv_facts_abi() {
    // push ebp; mov ebp,esp; mov eax,1; cdq; idiv ecx; pop ebp; ret
    // ECX is the this parameter; cdq defines EDX before idiv reads it.
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00,
                                  0x00, 0x99, 0xF7, 0xF9, 0x5D, 0xC3};
    codegen::FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(codegen::analyze_function(code_span(code), kBase, &analysis,
                                    &diagnostic));
    CHECK(diagnostic.code.empty());
    const codegen::AbiFacts facts = codegen::abi_facts_from_analysis(analysis);
    use_shared_facts_projection(facts);
    CHECK(analysis.facts.flags_read == 0);
    CHECK(analysis.facts.flags_written == 0);
    CHECK(analysis.facts.flags_undefined == codegen::kArithmeticFlags);
    CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
    CHECK(!facts.entry_live_in.contains(abi::Reg::EDX));
    CHECK(facts.exit_writes ==
          abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));
    CHECK(facts.flags_read == 0);
    CHECK(facts.flags_written == 0);
    CHECK(facts.stack_arg_reads.empty());
    CHECK(facts.normal_returns.size() == 1);
    const abi::GuestAbi abi =
        infer_ok("cdq/idiv thiscall", facts, abi::EcxRole::ThisParameter);
    expect_i32_eax_return(abi);
    CHECK(abi.this_loc.kind == abi::Location::Kind::Reg);
    CHECK(abi.this_loc.reg == abi::Reg::ECX);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(!abi.this_unused);
    CHECK(abi.params_count == 1);
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        CHECK(abi.params[0].index == 0);
        CHECK(abi.params[0].is_this);
        CHECK(abi.params[0].loc.kind == abi::Location::Kind::Reg);
        CHECK(abi.params[0].loc.reg == abi::Reg::ECX);
        CHECK(abi.params[0].loc.reg_width == 32);
    }
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == facts.exit_writes);
    CHECK(abi.writes ==
          abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));
}

void test_rol_facts_abi() {
    // push ebp; mov ebp,esp; mov eax,ecx; rol eax,0Bh; pop ebp; ret
    // ECX is the this parameter; the ROL read-modify-write adds no memory
    // access and leaves the ABI shape unchanged.
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0xC1,
                                  0xC0, 0x0B, 0x5D, 0xC3};
    codegen::FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(codegen::analyze_function(code_span(code), kBase, &analysis,
                                    &diagnostic));
    CHECK(diagnostic.code.empty());
    const codegen::AbiFacts facts = codegen::abi_facts_from_analysis(analysis);
    use_shared_facts_projection(facts);
    CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
    CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    CHECK(analysis.facts.flags_read == 0);
    CHECK(analysis.facts.flags_written == codegen::kFlagCf);
    CHECK(analysis.facts.flags_undefined == codegen::kFlagOf);
    CHECK(facts.memory_reads.empty());
    CHECK(facts.memory_writes.empty());
    CHECK(facts.stack_arg_reads.empty());
    CHECK(facts.normal_returns.size() == 1);
    const abi::GuestAbi abi =
        infer_ok("rol thiscall", facts, abi::EcxRole::ThisParameter);
    expect_i32_eax_return(abi);
    CHECK(abi.this_loc.kind == abi::Location::Kind::Reg);
    CHECK(abi.this_loc.reg == abi::Reg::ECX);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(!abi.this_unused);
    CHECK(abi.params_count == 1);
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        CHECK(abi.params[0].index == 0);
        CHECK(abi.params[0].is_this);
        CHECK(abi.params[0].loc.kind == abi::Location::Kind::Reg);
        CHECK(abi.params[0].loc.reg == abi::Reg::ECX);
        CHECK(abi.params[0].loc.reg_width == 32);
    }
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == facts.exit_writes);
    CHECK(abi.writes == abi::RegSet::of(abi::Reg::EAX));
}

void test_eh_push_cookie_facts_abi() {
    // Standard C++ EH frame with a push-form GS cookie triple; the GS push is
    // a prologue temp (not a callee-saved save), so EAX is neither entry
    // live-in nor saved_restored, while the body write makes it an exit write.
    const codegen::AbiFacts facts = analyze_ok(
        "EH GS push-cookie",
        {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x02, 0x99, 0x51, 0x00,
         0x64, 0xA1, 0, 0, 0, 0, 0x50, 0x83, 0xEC, 0x20,
         0x53, 0x56, 0x57, 0xA1, 0x68, 0x9A, 0x55, 0x00, 0x33, 0xC5,
         0x50, 0x8D, 0x45, 0xF4, 0x64, 0xA3, 0, 0, 0, 0,
         0xB8, 0x01, 0, 0, 0, 0x8B, 0x4D, 0xF4, 0x64, 0x89, 0x0D, 0, 0, 0, 0,
         0x59, 0x5F, 0x5E, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3});
    use_shared_facts_projection(facts);
    CHECK(facts.stack_base_model == codegen::StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(!facts.entry_live_in.contains(abi::Reg::EAX));
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes.contains(abi::Reg::EAX));
    CHECK(facts.exit_writes ==
          abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX));
    CHECK(facts.saved_restored.size() == 3);
    abi::RegSet saved;
    for (const codegen::SavedRestored& item : facts.saved_restored) {
        saved.add(item.reg);
        CHECK(!item.restore_eas.empty());
    }
    CHECK(saved == abi::RegSet::of(abi::Reg::EBX)
                        .with(abi::Reg::ESI)
                        .with(abi::Reg::EDI));
    CHECK(!saved.contains(abi::Reg::EAX));

    const abi::GuestAbi abi = infer_ok("EH GS push-cookie", facts);
    expect_minimal_abi(abi, facts.exit_writes, 0, abi::CleanupOwner::Caller);
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.writes == facts.exit_writes);
}

}  // namespace

int main() {
    test_unified_minimal_and_writes();
    test_call_result_eax_workaround();
    test_unified_stack_params_and_cleanup();
    test_ecx_roles();
    test_fixed_byte_stack_arg_destructor();
    test_facts_auto_role();
    test_multiple_returns_and_saved_restored();
    test_shared_policy_negative_cases();
    test_out_null_and_diagnostic_contracts();
    test_abi_evidence_mapping_and_non_abi_facts();
    test_direct_infer_guest_abi();
    test_function_table_insert();
    test_mul_setcc_facts_abi();
    test_cdq_idiv_facts_abi();
    test_rol_facts_abi();
    test_eh_push_cookie_facts_abi();

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "abi_inference_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "abi_inference_probe: OK (%d checks; unified facts projection, generic "
        "shared policy/inference, ECX roles, stack/cleanup geometry, negatives, "
        "diagnostics, FunctionTable insert)\n",
        g_checks);
    return 0;
}
