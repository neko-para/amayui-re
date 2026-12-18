// Module 02 slice 02-1 probe: minimal leaf ABI inference for the first
// vertical slice from 03 S1b AbiFacts.
//
// Positive cases first run module 03's analyze_leaf_facts on hand-written
// x86-32 byte sequences and then feed the resulting facts to 02-1. Negative
// cases use both 03-produced facts and hand-built AbiFacts with a single
// violated precondition. Expected values come from design 02
// §2.4.2/§2.4.3/§4.1 and src/abi/abi_inference.h, never from the game, saves,
// corpus, or the old emulator. This probe checks the inference library and
// its use with the 02-0 FunctionTable only; it does not infer function
// discovery, CFG/flags, or full ABI.

#include "abi/abi_inference.h"
#include "abi/function_table.h"
#include "codegen/abi_facts.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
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

// Minimal facts that satisfy every 02-1 precondition, used as the baseline for
// single-field negative cases. The positive cases come from 03 instead.
codegen::AbiFacts base_facts() {
    codegen::AbiFacts facts;
    facts.scope = codegen::AbiFactsScope::V1StraightLineLeaf;
    facts.entry_live_in = abi::RegSet{};
    facts.exit_writes = abi::RegSet::of(abi::Reg::EAX);
    codegen::NormalReturn normal_return;
    normal_return.ea = kBase + 0x10;
    normal_return.ret_imm_bytes = 0;
    normal_return.tail_jump = false;
    facts.normal_returns.push_back(normal_return);
    facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
    facts.frame_unknown = false;
    return facts;
}

bool analyze_bytes(std::initializer_list<u8> bytes, guest_ea ea,
                   codegen::AbiFacts* facts, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_leaf_facts(
        std::span<const u8>(code.data(), code.size()), ea, ea, facts,
        diagnostic);
}

codegen::AbiFacts analyze_ok(const char* label,
                             std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts = base_facts();
    Diagnostic diagnostic;
    if (!analyze_bytes(bytes, kBase, &facts, &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_leaf_facts failed code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

codegen::AbiFacts analyze_v2_ok(const char* label,
                               std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts = base_facts();
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_simple_frame_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_simple_frame_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_ok(const char* label, const codegen::AbiFacts& facts,
                       guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok =
        abi::infer_leaf_abi_from_facts(facts, function_ea, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_leaf_abi_from_facts failed code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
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

// Expect a failure with the shared diagnostic shape and an untouched *out.
Diagnostic expect_infer_failure(const char* label,
                                const codegen::AbiFacts& facts,
                                guest_ea function_ea,
                                const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok =
        abi::infer_leaf_abi_from_facts(facts, function_ea, &out, &diagnostic);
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

void test_mov_add_ret() {
    const codegen::AbiFacts facts = analyze_ok(
        "mov eax,7; add eax,8; ret",
        {0xB8, 0x07, 0x00, 0x00, 0x00, 0x83, 0xC0, 0x08, 0xC3});
    CHECK(facts.scope == codegen::AbiFactsScope::V1StraightLineLeaf);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    CHECK(!facts.frame_unknown);
    CHECK(facts.stack_base_model == codegen::StackBaseModel::NoStackAccess);
    CHECK(facts.normal_returns.size() == 1);
    if (facts.normal_returns.size() == 1) {
        CHECK(facts.normal_returns[0].ea == kBase + 8);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
        CHECK(!facts.normal_returns[0].tail_jump);
    }

    const abi::GuestAbi abi = infer_ok("mov/add/ret", facts);
    expect_minimal_abi(abi, abi::RegSet::of(abi::Reg::EAX), 0,
                       abi::CleanupOwner::Caller);
}

void test_zeroing_idiom() {
    // xor eax,eax is the zeroing idiom: facts have no entry live-in and EAX is
    // still a written exit register, so 02-1 infers the same minimal ABI.
    const codegen::AbiFacts facts =
        analyze_ok("xor eax,eax; ret", {0x31, 0xC0, 0xC3});
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    CHECK(facts.normal_returns.size() == 1);
    if (facts.normal_returns.size() == 1) {
        CHECK(facts.normal_returns[0].ea == kBase + 2);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
        CHECK(!facts.normal_returns[0].tail_jump);
    }

    const abi::GuestAbi abi = infer_ok("xor eax,eax; ret", facts);
    expect_minimal_abi(abi, abi::RegSet::of(abi::Reg::EAX), 0,
                       abi::CleanupOwner::Caller);
}

void test_other_gpr_writes_are_not_parameters_or_i64() {
    // mov ecx,1; mov eax,ecx; ret: ECX is written by the function, not read on
    // entry, so it is an exit write, not a parameter.
    {
        const codegen::AbiFacts facts = analyze_ok(
            "mov ecx,1; mov eax,ecx; ret",
            {0xB9, 0x01, 0x00, 0x00, 0x00, 0x89, 0xC8, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX));
        const abi::GuestAbi abi = infer_ok("ecx write", facts);
        expect_minimal_abi(
            abi, abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX), 0,
            abi::CleanupOwner::Caller);
    }

    // mov ecx,1; mov edx,2; mov eax,ecx; ret: EDX is an exit write too.
    // 02-1 records it in `writes` but does not turn it into an I64 return:
    // the return is still I32 with regs == {EAX} only.
    {
        const codegen::AbiFacts facts = analyze_ok(
            "mov ecx,1; mov edx,2; mov eax,ecx; ret",
            {0xB9, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00, 0x00, 0x00,
             0x89, 0xC8, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              abi::RegSet::of(abi::Reg::EAX)
                  .with(abi::Reg::ECX)
                  .with(abi::Reg::EDX));
        const abi::GuestAbi abi = infer_ok("ecx/edx writes", facts);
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

void test_plain_ret_and_nonzero_ret_imm_rejected() {
    // Plain `ret` (no imm) gives ret_imm_bytes = 0 -> Caller cleanup.
    {
        const codegen::AbiFacts facts =
            analyze_ok("mov eax,7; ret", {0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3});
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
        }
        const abi::GuestAbi abi = infer_ok("plain ret", facts);
        expect_minimal_abi(abi, abi::RegSet::of(abi::Reg::EAX), 0,
                           abi::CleanupOwner::Caller);
    }

    // Non-zero ret imm is rejected: 02-1 has no stack_arg_bytes facts to
    // cross-check callee-cleanup stack parameters (design 02 §2.4.3), so it
    // must not guess Callee cleanup or a stack_bytes_conflict.
    {
        const codegen::AbiFacts facts = analyze_ok(
            "mov eax,7; ret 8",
            {0xB8, 0x07, 0x00, 0x00, 0x00, 0xC2, 0x08, 0x00});
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ret_imm_bytes == 8);
        }
        expect_infer_failure("ret 8 (non-zero ret imm)", facts, kBase,
                             "facts_ret_imm_bytes");
    }
}

void test_03_facts_negative_cases() {
    // A structural frame form makes 03 report frame_unknown=true and
    // stack_base_model=Unknown; 02-1 must not guess parameters.
    {
        const codegen::AbiFacts facts =
            analyze_ok("push ebp; mov ebp,esp; mov eax,7; ret",
                       {0x55, 0x89, 0xE5, 0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3});
        CHECK(facts.frame_unknown);
        CHECK(facts.stack_base_model == codegen::StackBaseModel::Unknown);
        expect_infer_failure("frame unknown", facts, kBase,
                             "facts_frame_unknown");
    }

    // Entry live-in EAX: facts are otherwise a valid EAX-return leaf, but
    // 02-1 does not infer register parameters.
    {
        const codegen::AbiFacts facts =
            analyze_ok("add eax,1; ret", {0x83, 0xC0, 0x01, 0xC3});
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EAX));
        expect_infer_failure("live-in eax", facts, kBase,
                             "facts_entry_live_in");
    }

    // Entry live-in ECX (no implicit this in 02-1).
    {
        const codegen::AbiFacts facts =
            analyze_ok("mov eax,ecx; ret", {0x89, 0xC8, 0xC3});
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        expect_infer_failure("live-in ecx", facts, kBase,
                             "facts_entry_live_in");
    }

    // No EAX write -> no slice I32/EAX return, and 02-1 does not infer Void.
    {
        const codegen::AbiFacts facts = analyze_ok(
            "mov ecx,1; ret", {0xB9, 0x01, 0x00, 0x00, 0x00, 0xC3});
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::ECX));
        expect_infer_failure("exit without eax", facts, kBase,
                             "facts_exit_writes");
    }

    // Bare `ret` has no exit writes at all.
    {
        const codegen::AbiFacts facts = analyze_ok("ret", {0xC3});
        CHECK(facts.exit_writes.mask() == 0);
        expect_infer_failure("bare ret", facts, kBase, "facts_exit_writes");
    }
}

void test_manual_negative_facts() {
    {
        codegen::AbiFacts facts = base_facts();
        facts.scope = codegen::AbiFactsScope::Unanalyzed;
        expect_infer_failure("scope unanalyzed", facts, kBase, "facts_scope");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.frame_unknown = true;
        expect_infer_failure("frame_unknown true", facts, kBase,
                             "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        expect_infer_failure("stack base unknown", facts, kBase,
                             "facts_stack_base_model");
    }
    {
        codegen::AbiFacts facts = base_facts();
        codegen::StackArgRead read;
        read.address = kBase + 4;
        read.width_bits = 32;
        facts.stack_arg_reads.push_back(read);
        expect_infer_failure("stack arg reads non-empty", facts, kBase,
                             "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_failure("arg address taken non-empty", facts, kBase,
                             "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_failure("entry live-in eax (manual)", facts, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::ECX);
        expect_infer_failure("entry live-in ecx (manual)", facts, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_failure("entry live-in edx (manual)", facts, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EBX)
                                  .with(abi::Reg::ESI)
                                  .with(abi::Reg::EDI)
                                  .with(abi::Reg::EBP);
        expect_infer_failure("entry live-in ebx/esi/edi/ebp (manual)", facts,
                             kBase, "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.entry_live_in =
            abi::RegSet::of(abi::Reg::ST0).with(abi::Reg::XMM0);
        expect_infer_failure("entry live-in st0/xmm0 (manual)", facts, kBase,
                             "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns.clear();
        expect_infer_failure("no normal returns", facts, kBase,
                             "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns.push_back(facts.normal_returns[0]);
        expect_infer_failure("two normal returns", facts, kBase,
                             "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.normal_returns[0].tail_jump = true;
        expect_infer_failure("tail jump", facts, kBase, "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet::of(abi::Reg::ECX);
        expect_infer_failure("exit lacks eax", facts, kBase,
                             "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = base_facts();
        facts.exit_writes = abi::RegSet{};
        expect_infer_failure("exit empty", facts, kBase,
                             "facts_exit_writes");
    }
}

void test_out_null_and_null_diagnostic() {
    // Null out is rejected defensively; the diagnostic still names fn_ea.
    {
        const codegen::AbiFacts facts = base_facts();
        Diagnostic diagnostic = sentinel_diagnostic();
        CHECK(!abi::infer_leaf_abi_from_facts(facts, 0x401234, nullptr, &diagnostic));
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
    // Null out and null diagnostic must not crash.
    {
        const codegen::AbiFacts facts = base_facts();
        CHECK(!abi::infer_leaf_abi_from_facts(facts, kBase, nullptr, nullptr));
    }
    // Failure with a null diagnostic still leaves *out untouched.
    {
        codegen::AbiFacts facts = base_facts();
        facts.scope = codegen::AbiFactsScope::Unanalyzed;
        abi::GuestAbi out = sentinel_abi();
        CHECK(!abi::infer_leaf_abi_from_facts(facts, kBase, &out, nullptr));
        CHECK(same_abi(out, sentinel_abi()));
    }
    // Success with a null diagnostic works and still fills *out.
    {
        const codegen::AbiFacts facts = base_facts();
        abi::GuestAbi out = sentinel_abi();
        CHECK(abi::infer_leaf_abi_from_facts(facts, kBase, &out, nullptr));
        expect_minimal_abi(out, abi::RegSet::of(abi::Reg::EAX), 0,
                           abi::CleanupOwner::Caller);
    }
}

void test_function_ea_is_diagnostic_only() {
    // Non-zero function EA values produce the same ABI and leave the
    // diagnostic untouched.
    {
        const codegen::AbiFacts facts = base_facts();
        abi::GuestAbi out_a = sentinel_abi();
        abi::GuestAbi out_b = sentinel_abi();
        Diagnostic diag_a = sentinel_diagnostic();
        Diagnostic diag_b = sentinel_diagnostic();
        CHECK(abi::infer_leaf_abi_from_facts(facts, 0x401000, &out_a, &diag_a));
        CHECK(abi::infer_leaf_abi_from_facts(facts, 0x40ABCD, &out_b, &diag_b));
        CHECK(same_diagnostic(diag_a, sentinel_diagnostic()));
        CHECK(same_diagnostic(diag_b, sentinel_diagnostic()));
        CHECK(same_abi(out_a, out_b));
        CHECK(out_b.id == abi::kUnknownAbi);
    }
    // function_ea == 0 is rejected as the reserved null guest_fn32 (identity
    // defense, not an ABI rule); *out stays unchanged and fn_ea records 0.
    {
        const codegen::AbiFacts facts = base_facts();
        expect_infer_failure("function_ea zero", facts, 0, "function_ea");
    }
    // Failure with different non-zero function EA values reports the same
    // code/reason/form and sets fn_ea to the value passed by the caller.
    {
        codegen::AbiFacts facts = base_facts();
        facts.scope = codegen::AbiFactsScope::Unanalyzed;
        abi::GuestAbi out_a = sentinel_abi();
        abi::GuestAbi out_b = sentinel_abi();
        Diagnostic diag_a;
        Diagnostic diag_b;
        CHECK(!abi::infer_leaf_abi_from_facts(facts, 0x401000, &out_a, &diag_a));
        CHECK(!abi::infer_leaf_abi_from_facts(facts, 0x40ABCD, &out_b, &diag_b));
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

void test_function_table_insert() {
    const std::vector<u8> code = {0xB8, 0x07, 0x00, 0x00, 0x00,
                                  0x83, 0xC0, 0x08, 0xC3};
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    CHECK(codegen::analyze_leaf_facts(
        std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
        &diagnostic));

    abi::GuestAbi inferred = sentinel_abi();
    Diagnostic infer_diagnostic = sentinel_diagnostic();
    CHECK(abi::infer_leaf_abi_from_facts(facts, kBase, &inferred,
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
    range.end = kBase + static_cast<guest_ea>(code.size());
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
    const auto first_id =
        entry != nullptr ? entry->id : abi::kInvalidFnId;
    const auto first_abi_id =
        entry != nullptr ? entry->abi_id : abi::kUnknownAbi;

    // A second root with the same inferred shape shares the AbiId; the table
    // does not care that the ABI came from 02-1 inference.
    ModuleFnDesc desc2 = desc;
    desc2.ea = kBase + 0x100;
    desc2.rva = 0x1100;
    abi::CodeRange range2 = range;
    range2.begin = desc2.ea;
    range2.end = desc2.ea + static_cast<guest_ea>(code.size());

    abi::GuestAbi inferred2 = sentinel_abi();
    CHECK(abi::infer_leaf_abi_from_facts(facts, desc2.ea, &inferred2,
                                 &infer_diagnostic));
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

const std::initializer_list<u8> kV2TargetBytes = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xC0, 0xA0, 0x33,
    0xD2, 0xF7, 0x75, 0x0C, 0x5D, 0xC3};

const std::initializer_list<u8> kV2MemoryTargetBytes = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x8B, 0x55, 0x0C,
    0x8B, 0x02, 0x8B, 0x09, 0x2B, 0x08, 0x8B, 0xC1, 0x5D, 0xC3};

abi::GuestAbi infer_v2_ok(const char* label, const codegen::AbiFacts& facts,
                          guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_simple_frame_abi_from_facts(
        facts, function_ea, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_simple_frame_abi_from_facts failed "
                     "code=%s reason=%s\\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

void expect_v2_abi_n(const abi::GuestAbi& abi, const abi::RegSet& writes,
                     std::size_t expected_params) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.this_loc.kind == abi::Location::Kind::None);
    CHECK(abi.this_loc.reg == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_hi == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == expected_params);
    CHECK(abi.params.size() == expected_params);
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const abi::GuestParam& p = abi.params[i];
        CHECK(p.index == i);
        CHECK(p.cls == abi::AbiClass::I32);
        CHECK(p.size == 4);
        CHECK(p.loc.kind == abi::Location::Kind::Stack);
        CHECK(p.loc.stack_off == i * 4);
        CHECK(p.loc.size == 4);
        CHECK(p.loc.reg == abi::Reg::NONE);
        CHECK(p.loc.reg_hi == abi::Reg::NONE);
        CHECK(p.loc.reg_width == 32);
        CHECK(!p.is_this);
        CHECK(p.name_hint == nullptr);
    }
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == writes);
}

void expect_v2_abi(const abi::GuestAbi& abi, const abi::RegSet& writes) {
    expect_v2_abi_n(abi, writes, 2);
}

Diagnostic expect_infer_v2_failure(const char* label,
                                   const codegen::AbiFacts& facts,
                                   guest_ea function_ea,
                                   const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_simple_frame_abi_from_facts(
        facts, function_ea, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected V2 inference failure, got "
                             "success\\n",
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
                             "FAIL %s: expected form '%s', got '%s'\\n", label,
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

codegen::AbiFacts analyze_v2_memory_ok(const char* label,
                                      std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts = base_facts();
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_memory_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_memory_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_memory_ok(const char* label,
                                 const codegen::AbiFacts& facts,
                                 guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_memory_abi_from_facts(facts, function_ea,
                                                        &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_memory_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

Diagnostic expect_infer_v2_memory_failure(const char* label,
                                          const codegen::AbiFacts& facts,
                                          guest_ea function_ea,
                                          const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_memory_abi_from_facts(facts, function_ea,
                                                        &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory inference failure, got "
                     "success\n",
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

void test_v2_memory_inference() {
    const codegen::AbiFacts facts =
        analyze_v2_memory_ok("V2 memory target", kV2MemoryTargetBytes);
    CHECK(facts.scope == codegen::AbiFactsScope::V2MemoryLeaf);
    CHECK(facts.stack_base_model == codegen::StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes ==
          (abi::RegSet::of(abi::Reg::EAX)
               .with(abi::Reg::ECX)
               .with(abi::Reg::EDX)));
    CHECK(facts.stack_arg_reads.size() == 2);
    // General guest memory reads do not change the ABI: still two I32 stack
    // parameters, I32/EAX return, Caller cleanup, this_unused.
    const abi::GuestAbi abi =
        infer_v2_memory_ok("V2 memory two stack params", facts);
    expect_v2_abi(abi,
                  abi::RegSet::of(abi::Reg::EAX)
                      .with(abi::Reg::ECX)
                      .with(abi::Reg::EDX));

    // Scope is closed in both directions: simple facts are not accepted by
    // the memory inference and memory facts are not accepted by the simple
    // inference.
    {
        abi::GuestAbi out = sentinel_abi();
        Diagnostic diagnostic;
        const bool ok = abi::infer_v2_simple_frame_abi_from_facts(
            facts, kBase, &out, &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.code == kCodeAbiMissing);
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "facts_scope");
        CHECK(same_abi(out, sentinel_abi()));
    }
    {
        abi::GuestAbi out = sentinel_abi();
        Diagnostic diagnostic;
        const bool ok = abi::infer_v2_memory_abi_from_facts(
            facts, 0, &out, &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.code == kCodeAbiMissing);
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "function_ea");
        CHECK(same_abi(out, sentinel_abi()));
    }
    {
        const codegen::AbiFacts simple =
            analyze_v2_ok("V2 simple baseline", kV2TargetBytes);
        expect_infer_v2_memory_failure(
            "V2 memory inference rejects simple scope", simple, kBase,
            "facts_scope");
    }
    // Same precondition checks as V2 simple-frame inference: a live-in
    // register in memory facts is still not a stack parameter.
    {
        codegen::AbiFacts live = facts;
        live.entry_live_in = abi::RegSet::of(abi::Reg::ECX);
        expect_infer_v2_memory_failure(
            "V2 memory inference entry live-in", live, kBase,
            "facts_entry_live_in");
    }
    // One stack argument: the real getter target shape. One [ebp+8] read
    // yields one I32 stack param at Stack(0); the general 32-bit and byte
    // movzx reads do not change the ABI.
    {
        const codegen::AbiFacts getter_facts = analyze_v2_memory_ok(
            "V2 memory getter target",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x0F, 0xB6,
             0x41, 0x04, 0x5D, 0xC3});
        CHECK(getter_facts.scope == codegen::AbiFactsScope::V2MemoryLeaf);
        CHECK(getter_facts.entry_live_in.mask() == 0);
        CHECK(getter_facts.stack_arg_reads.size() == 1);
        if (getter_facts.stack_arg_reads.size() == 1) {
            CHECK(getter_facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(getter_facts.stack_arg_reads[0].width_bits == 32);
        }
        CHECK(getter_facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        const abi::GuestAbi getter_abi =
            infer_v2_memory_ok("V2 memory getter one stack param",
                               getter_facts);
        expect_v2_abi_n(getter_abi,
                        abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX),
                        1);
    }
    // A lone [ebp+0Ch] read is not a one-parameter cdecl shape.
    {
        const codegen::AbiFacts lone_arg1 = analyze_v2_memory_ok(
            "V2 memory lone [ebp+0Ch]",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x5D, 0xC3});
        CHECK(lone_arg1.stack_arg_reads.size() == 1);
        expect_infer_v2_memory_failure(
            "V2 memory inference lone arg1", lone_arg1, kBase,
            "facts_stack_arg_slots");
    }
    // More than two stack-argument reads is outside the closed V2 memory
    // shape (03 facts would not produce this, but hand-built facts must not
    // become an invented ABI).
    {
        codegen::AbiFacts too_many = facts;
        too_many.stack_arg_reads.push_back(too_many.stack_arg_reads[0]);
        expect_infer_v2_memory_failure(
            "V2 memory inference three stack args", too_many, kBase,
            "facts_stack_arg_reads");
    }
}

void test_v2_inference() {
    // Positive: two 32-bit stack parameters, I32/EAX return, Caller cleanup.
    {
        const codegen::AbiFacts facts =
            analyze_v2_ok("V2 target sequence", kV2TargetBytes);
        CHECK(facts.scope == codegen::AbiFactsScope::V2SimpleFrameLeaf);
        CHECK(facts.stack_base_model == codegen::StackBaseModel::EbpFrame);
        CHECK(!facts.frame_unknown);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX)));
        CHECK(facts.stack_arg_reads.size() == 2);
        const abi::GuestAbi abi = infer_v2_ok("V2 two stack params", facts);
        expect_v2_abi(abi,
                      abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX));
    }

    // Negative: a register live-in (ECX) is not a stack parameter.
    {
        const codegen::AbiFacts facts =
            analyze_v2_ok("V2 ECX live-in",
                          {0x55, 0x89, 0xE5, 0x89, 0xC8, 0x5D, 0xC3});
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        expect_infer_v2_failure("V2 entry live-in", facts, kBase,
                                "facts_entry_live_in");
    }

    // Negative: only one stack argument read (missing arg).
    {
        const codegen::AbiFacts facts =
            analyze_v2_ok("V2 one stack arg",
                          {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
        CHECK(facts.stack_arg_reads.size() == 1);
        expect_infer_v2_failure("V2 one stack arg", facts, kBase,
                                "facts_stack_arg_reads");
    }

    // Negative: three stack argument reads (extra arg).
    {
        const codegen::AbiFacts facts = analyze_v2_ok(
            "V2 three stack args",
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B,
             0x55, 0x10, 0x5D, 0xC3});
        CHECK(facts.stack_arg_reads.size() == 3);
        expect_infer_v2_failure("V2 three stack args", facts, kBase,
                                "facts_stack_arg_reads");
    }

    // Negative: two reads at a non-standard slot pair (missing/extra args).
    {
        const codegen::AbiFacts facts = analyze_v2_ok(
            "V2 gap stack args",
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x10, 0x5D,
             0xC3});
        CHECK(facts.stack_arg_reads.size() == 2);
        expect_infer_v2_failure("V2 gapped stack args", facts, kBase,
                                "facts_stack_arg_slots");
    }

    // Negative: manual facts with frame/scope/stack-arg defects.
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.scope = codegen::AbiFactsScope::V1StraightLineLeaf;
        expect_infer_v2_failure("V2 wrong scope", facts, kBase,
                                "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.frame_unknown = true;
        expect_infer_v2_failure("V2 frame unknown", facts, kBase,
                                "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_failure("V2 stack model", facts, kBase,
                                "facts_stack_base_model");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.stack_arg_reads[0].ebp_relative = false;
        expect_infer_v2_failure("V2 non-EBP-relative read", facts, kBase,
                                "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.stack_arg_reads[0].written_before_read = true;
        expect_infer_v2_failure("V2 written-before-read slot", facts, kBase,
                                "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_failure("V2 arg address taken", facts, kBase,
                                "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_v2_failure("V2 non-zero ret imm", facts, kBase,
                                "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.normal_returns.push_back(facts.normal_returns[0]);
        expect_infer_v2_failure("V2 two normal returns", facts, kBase,
                                "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_failure("V2 tail jump", facts, kBase,
                                "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_v2_failure("V2 exit lacks EAX", facts, kBase,
                                "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_ok("V2 baseline", kV2TargetBytes);
        expect_infer_v2_failure("V2 function_ea zero", facts, 0, "function_ea");
    }
}


codegen::AbiFacts analyze_v2_flag_ok(const char* label,
                                     std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts = base_facts();
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_flag_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_flag_facts failed code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_flag_ok(const char* label,
                               const codegen::AbiFacts& facts,
                               guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_flag_abi_from_facts(facts, function_ea, &out,
                                                      &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_flag_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

Diagnostic expect_infer_v2_flag_failure(const char* label,
                                        const codegen::AbiFacts& facts,
                                        guest_ea function_ea,
                                        const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_flag_abi_from_facts(facts, function_ea, &out,
                                                      &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag inference failure, got "
                     "success\n",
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

void test_v2_flag_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x8B, 0x55,
        0x0C, 0x8B, 0x02, 0x8B, 0x09, 0x39, 0x08, 0x1B, 0xD2, 0xF7,
        0xDA, 0x8D, 0x44, 0x12, 0xFF, 0x5D, 0xC3};

    // Positive: two I32 stack params, I32/EAX, Caller/0, one return, writes
    // EAX/ECX/EDX. Flags are facts, not parameters or a return value.
    {
        const codegen::AbiFacts facts =
            analyze_v2_flag_ok("V2 flag target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2FlagLeaf);
        const abi::GuestAbi inferred = infer_v2_flag_ok("V2 flag target", facts);
        expect_v2_abi_n(inferred, abi::RegSet::of(abi::Reg::EAX)
                                      .with(abi::Reg::ECX)
                                      .with(abi::Reg::EDX),
                        2);
        CHECK(facts.flags_read == codegen::kFlagCf);
        CHECK(facts.flags_written ==
              (codegen::kFlagCf | codegen::kFlagZf));

        // Changing only the flags facts must not change the inferred ABI:
        // flags are never parameters or a return value.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_read = 0;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_flag_ok("V2 flag no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));
        codegen::AbiFacts all_flags = facts;
        all_flags.flags_read = codegen::kFlagCf | codegen::kFlagZf;
        all_flags.flags_written = codegen::kFlagCf | codegen::kFlagZf;
        const abi::GuestAbi inferred_all_flags =
            infer_v2_flag_ok("V2 flag all flags", all_flags);
        CHECK(same_abi(inferred, inferred_all_flags));
    }

    // Negative: scope/frame/stack/return/writes/identity preconditions.
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.scope = codegen::AbiFactsScope::V2MemoryLeaf;
        expect_infer_v2_flag_failure("V2 flag wrong scope", facts, kBase,
                                     "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_v2_flag_failure("V2 flag entry live-in", facts, kBase,
                                     "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_flag_failure("V2 flag arg address taken", facts, kBase,
                                     "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.stack_arg_reads.pop_back();
        expect_infer_v2_flag_failure("V2 flag one stack arg", facts, kBase,
                                     "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.stack_arg_reads[1].ebp_disp = 16;
        expect_infer_v2_flag_failure("V2 flag bad stack slot", facts, kBase,
                                     "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.normal_returns.push_back(facts.normal_returns[0]);
        expect_infer_v2_flag_failure("V2 flag two normal returns", facts, kBase,
                                     "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_v2_flag_failure("V2 flag non-zero ret imm", facts, kBase,
                                     "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_flag_failure("V2 flag tail jump", facts, kBase,
                                     "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_v2_flag_failure("V2 flag exit lacks EAX", facts, kBase,
                                     "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        expect_infer_v2_flag_failure("V2 flag function_ea zero", facts, 0,
                                     "function_ea");
    }
    {
        codegen::AbiFacts facts = analyze_v2_flag_ok("V2 flag baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_flag_failure("V2 flag frame unknown", facts, kBase,
                                     "facts_frame_unknown");
    }
}


// ---- Probe-only V2 I64 inference helpers -----------------------------------

codegen::AbiFacts analyze_v2_i64_ok(const char* label,
                                    std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_i64_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_i64_facts failed code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_i64_ok(const char* label,
                              const codegen::AbiFacts& facts,
                              guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_i64_abi_from_facts(facts, function_ea, &out,
                                                     &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_i64_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

void expect_v2_i64_abi(const abi::GuestAbi& abi, const abi::RegSet& writes) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.this_loc.kind == abi::Location::Kind::None);
    CHECK(abi.this_loc.reg == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_hi == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == 1);
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        const abi::GuestParam& p = abi.params[0];
        CHECK(p.index == 0);
        CHECK(p.cls == abi::AbiClass::I32);
        CHECK(p.size == 4);
        CHECK(p.loc.kind == abi::Location::Kind::Stack);
        CHECK(p.loc.stack_off == 0);
        CHECK(p.loc.size == 4);
        CHECK(p.loc.reg == abi::Reg::NONE);
        CHECK(p.loc.reg_hi == abi::Reg::NONE);
        CHECK(p.loc.reg_width == 32);
        CHECK(!p.is_this);
        CHECK(p.name_hint == nullptr);
    }
    CHECK(abi.ret.kind == abi::RetKind::I64);
    CHECK(abi.ret.value_cls == abi::AbiClass::I64);
    CHECK(abi.ret.regs ==
          (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX)));
    CHECK(abi.ret.width_bits == 64);
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == writes);
}

Diagnostic expect_infer_v2_i64_failure(const char* label,
                                       const codegen::AbiFacts& facts,
                                       guest_ea function_ea,
                                       const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_i64_abi_from_facts(facts, function_ea, &out,
                                                     &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 inference failure, got "
                     "success\n",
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

void test_v2_i64_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
        0x0F, 0xB6, 0x41, 0x0D, 0x99, 0x0F, 0xA4, 0xC2,
        0x08, 0x56, 0xC1, 0xE0, 0x08, 0x8B, 0xF0, 0x0F,
        0xB6, 0x41, 0x0C, 0x57, 0x8B, 0xFA, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x0B, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x0A, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x09, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x08, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x07, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0x99, 0xC1, 0xE6, 0x08, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x06, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xC6, 0x0B, 0xD7, 0x5F, 0x5E, 0x5D, 0xC3,
    };

    {
        const codegen::AbiFacts facts =
            analyze_v2_i64_ok("V2 I64 target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2I64Leaf);
        CHECK(facts.saved_restored.size() == 2);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        const abi::GuestAbi inferred = infer_v2_i64_ok("V2 I64 target", facts);
        expect_v2_i64_abi(inferred,
                          abi::RegSet::of(abi::Reg::EAX)
                              .with(abi::Reg::ECX)
                              .with(abi::Reg::EDX));
        // Flags written by shl/shld/or are facts only; they do not become
        // parameters or a return value.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_i64_ok("V2 I64 no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));
    }

    // Negative: scope/frame/stack/return/writes/saved-restored preconditions.
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.scope = codegen::AbiFactsScope::V2FlagLeaf;
        expect_infer_v2_i64_failure("V2 I64 wrong scope", facts, kBase,
                                    "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_i64_failure("V2 I64 entry live-in", facts, kBase,
                                    "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_i64_failure("V2 I64 arg address taken", facts, kBase,
                                    "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.stack_arg_reads.clear();
        expect_infer_v2_i64_failure("V2 I64 zero stack args", facts, kBase,
                                    "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.stack_arg_reads.push_back(facts.stack_arg_reads[0]);
        expect_infer_v2_i64_failure("V2 I64 two stack args", facts, kBase,
                                    "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.stack_arg_reads[0].ebp_disp = 12;
        expect_infer_v2_i64_failure("V2 I64 bad stack slot", facts, kBase,
                                    "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.normal_returns.push_back(facts.normal_returns[0]);
        expect_infer_v2_i64_failure("V2 I64 two normal returns", facts, kBase,
                                    "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_v2_i64_failure("V2 I64 non-zero ret imm", facts, kBase,
                                    "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_i64_failure("V2 I64 tail jump", facts, kBase,
                                    "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_i64_failure("V2 I64 exit lacks EDX", facts, kBase,
                                    "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_v2_i64_failure("V2 I64 exit lacks EAX", facts, kBase,
                                    "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.exit_writes = facts.exit_writes.with(abi::Reg::ESI);
        expect_infer_v2_i64_failure("V2 I64 saved ESI listed as clobber", facts,
                                    kBase, "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.saved_restored[0].restore_eas.clear();
        expect_infer_v2_i64_failure("V2 I64 saved register without restore",
                                    facts, kBase, "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        expect_infer_v2_i64_failure("V2 I64 function_ea zero", facts, 0,
                                    "function_ea");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_i64_failure("V2 I64 frame unknown", facts, kBase,
                                    "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = analyze_v2_i64_ok("V2 I64 baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_i64_failure("V2 I64 stack model", facts, kBase,
                                    "facts_stack_base_model");
    }
}


// ---- Probe-only V2 memory+shift inference helpers --------------------------

codegen::AbiFacts analyze_v2_shift_ok(const char* label,
                                      std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_shift_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_shift_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_shift_ok(const char* label,
                                const codegen::AbiFacts& facts,
                                guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_shift_abi_from_facts(facts, function_ea,
                                                       &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_shift_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

void expect_v2_shift_abi(const abi::GuestAbi& abi, const abi::RegSet& writes) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.this_loc.kind == abi::Location::Kind::None);
    CHECK(abi.this_loc.reg == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_hi == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == 1);
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        const abi::GuestParam& p = abi.params[0];
        CHECK(p.index == 0);
        CHECK(p.cls == abi::AbiClass::I32);
        CHECK(p.size == 4);
        CHECK(p.loc.kind == abi::Location::Kind::Stack);
        CHECK(p.loc.stack_off == 0);
        CHECK(p.loc.size == 4);
        CHECK(p.loc.reg == abi::Reg::NONE);
        CHECK(p.loc.reg_hi == abi::Reg::NONE);
        CHECK(p.loc.reg_width == 32);
        CHECK(!p.is_this);
        CHECK(p.name_hint == nullptr);
    }
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == writes);
}

Diagnostic expect_infer_v2_shift_failure(const char* label,
                                         const codegen::AbiFacts& facts,
                                         guest_ea function_ea,
                                         const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_shift_abi_from_facts(facts, function_ea, &out,
                                                       &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift inference failure, got "
                     "success\n",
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

void test_v2_shift_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
        0x0F, 0xB6, 0x41, 0x11, 0x0F, 0xB6, 0x51, 0x10,
        0xC1, 0xE0, 0x08, 0x0B, 0xC2, 0x0F, 0xB6, 0x51,
        0x0F, 0x0F, 0xB6, 0x49, 0x0E, 0xC1, 0xE0, 0x08,
        0x0B, 0xC2, 0xC1, 0xE0, 0x08, 0x0B, 0xC1, 0x5D,
        0xC3,
    };

    {
        const codegen::AbiFacts facts =
            analyze_v2_shift_ok("V2 shift target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2ShiftLeaf);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        const abi::GuestAbi inferred = infer_v2_shift_ok("V2 shift target", facts);
        expect_v2_shift_abi(inferred,
                            abi::RegSet::of(abi::Reg::EAX)
                                .with(abi::Reg::ECX)
                                .with(abi::Reg::EDX));
        // shl/or flags are facts only; they do not become parameters or a
        // return value.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_shift_ok("V2 shift no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));
    }

    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.scope = codegen::AbiFactsScope::V2MemoryLeaf;
        expect_infer_v2_shift_failure("V2 shift wrong scope", facts, kBase,
                                      "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_shift_failure("V2 shift entry live-in", facts, kBase,
                                      "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_shift_failure("V2 shift arg address taken", facts, kBase,
                                      "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.stack_arg_reads.clear();
        expect_infer_v2_shift_failure("V2 shift zero stack args", facts, kBase,
                                      "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.stack_arg_reads.push_back(facts.stack_arg_reads[0]);
        expect_infer_v2_shift_failure("V2 shift two stack args", facts, kBase,
                                      "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.stack_arg_reads[0].ebp_disp = 12;
        expect_infer_v2_shift_failure("V2 shift bad stack slot", facts, kBase,
                                      "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.normal_returns.push_back(facts.normal_returns[0]);
        expect_infer_v2_shift_failure("V2 shift two normal returns", facts, kBase,
                                      "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_v2_shift_failure("V2 shift non-zero ret imm", facts, kBase,
                                      "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_shift_failure("V2 shift tail jump", facts, kBase,
                                      "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::ECX).with(abi::Reg::EDX);
        expect_infer_v2_shift_failure("V2 shift exit lacks EAX", facts, kBase,
                                      "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        expect_infer_v2_shift_failure("V2 shift function_ea zero", facts, 0,
                                      "function_ea");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_shift_failure("V2 shift frame unknown", facts, kBase,
                                      "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = analyze_v2_shift_ok("V2 shift baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_shift_failure("V2 shift stack model", facts, kBase,
                                      "facts_stack_base_model");
    }
}


// ---- Probe-only V2 FP inference helpers ------------------------------------

codegen::AbiFacts analyze_v2_fp_ok(const char* label,
                                   std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_fp_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_fp_facts failed code=%s reason=%s\n",
                     label, diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_fp_ok(const char* label,
                             const codegen::AbiFacts& facts,
                             guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_fp_abi_from_facts(facts, function_ea, &out,
                                                    &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_fp_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

void expect_v2_fp_abi(const abi::GuestAbi& abi, const abi::RegSet& writes) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.this_loc.kind == abi::Location::Kind::None);
    CHECK(abi.this_loc.reg == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_hi == abi::Reg::NONE);
    CHECK(abi.this_loc.reg_width == 32);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == 1);
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        const abi::GuestParam& p = abi.params[0];
        CHECK(p.index == 0);
        CHECK(p.cls == abi::AbiClass::I32);
        CHECK(p.size == 4);
        CHECK(p.loc.kind == abi::Location::Kind::Stack);
        CHECK(p.loc.stack_off == 0);
        CHECK(p.loc.size == 4);
        CHECK(p.loc.reg == abi::Reg::NONE);
        CHECK(p.loc.reg_hi == abi::Reg::NONE);
        CHECK(p.loc.reg_width == 32);
        CHECK(!p.is_this);
        CHECK(p.name_hint == nullptr);
    }
    CHECK(abi.ret.kind == abi::RetKind::F64);
    CHECK(abi.ret.value_cls == abi::AbiClass::F64);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::ST0));
    CHECK(abi.ret.width_bits == 64);
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == writes);
}

Diagnostic expect_infer_v2_fp_failure(const char* label,
                                      const codegen::AbiFacts& facts,
                                      guest_ea function_ea,
                                      const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_fp_abi_from_facts(facts, function_ea, &out,
                                                    &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP inference failure, got success\n",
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

void test_v2_fp_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x25, 0x00,
        0x00, 0x80, 0xBF, 0x0D, 0x00, 0x00, 0x80, 0x3F,
        0x89, 0x45, 0x08, 0xD9, 0x45, 0x08, 0x5D, 0xC3,
    };

    {
        const codegen::AbiFacts facts =
            analyze_v2_fp_ok("V2 FP target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2FpLeaf);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ST0)));
        const abi::GuestAbi inferred =
            infer_v2_fp_ok("V2 FP target", facts);
        expect_v2_fp_abi(inferred,
                         abi::RegSet::of(abi::Reg::EAX)
                             .with(abi::Reg::ST0));
        // and/or flags are facts only; they do not become parameters or a
        // return value.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_fp_ok("V2 FP no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));
    }
    // Positive: the return marker is the ST0 exit write; no EAX write is
    // required by this inference.
    {
        const codegen::AbiFacts facts = analyze_v2_fp_ok(
            "V2 FP direct fld", {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0x5D,
                                 0xC3});
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::ST0));
        const abi::GuestAbi inferred =
            infer_v2_fp_ok("V2 FP direct fld", facts);
        expect_v2_fp_abi(inferred, abi::RegSet::of(abi::Reg::ST0));
    }

    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.scope = codegen::AbiFactsScope::V2ShiftLeaf;
        expect_infer_v2_fp_failure("V2 FP wrong scope", facts, kBase,
                                   "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_fp_failure("V2 FP entry live-in", facts, kBase,
                                   "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_fp_failure("V2 FP arg address taken", facts, kBase,
                                   "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        codegen::SavedRestored saved;
        saved.reg = abi::Reg::ESI;
        saved.save_ea = kBase + 1;
        saved.restore_eas.push_back(kBase + 20);
        facts.saved_restored.push_back(saved);
        expect_infer_v2_fp_failure("V2 FP saved ESI", facts, kBase,
                                   "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.flags_read = codegen::kFlagCf;
        expect_infer_v2_fp_failure("V2 FP flags read", facts, kBase,
                                   "facts_flags_read");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.stack_arg_reads.clear();
        expect_infer_v2_fp_failure("V2 FP zero stack args", facts, kBase,
                                   "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            facts.stack_arg_reads.erase(facts.stack_arg_reads.begin());
        }
        expect_infer_v2_fp_failure("V2 FP no read-before-write", facts, kBase,
                                   "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        for (auto& read : facts.stack_arg_reads) {
            read.written_before_read = false;
        }
        expect_infer_v2_fp_failure("V2 FP two parameter reads", facts, kBase,
                                   "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.stack_arg_reads[0].ebp_disp = 12;
        expect_infer_v2_fp_failure("V2 FP bad stack slot", facts, kBase,
                                   "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.normal_returns.push_back(facts.normal_returns[0]);
        expect_infer_v2_fp_failure("V2 FP two normal returns", facts, kBase,
                                   "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_infer_v2_fp_failure("V2 FP non-zero ret imm", facts, kBase,
                                   "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_fp_failure("V2 FP tail jump", facts, kBase,
                                   "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_fp_failure("V2 FP exit lacks ST0", facts, kBase,
                                   "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.exit_writes =
            abi::RegSet::of(abi::Reg::EAX)
                .with(abi::Reg::ST0)
                .with(abi::Reg::ESI);
        expect_infer_v2_fp_failure("V2 FP exit has ESI", facts, kBase,
                                   "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        expect_infer_v2_fp_failure("V2 FP function_ea zero", facts, 0,
                                   "function_ea");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_fp_failure("V2 FP frame unknown", facts, kBase,
                                   "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = analyze_v2_fp_ok("V2 FP baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_fp_failure("V2 FP stack model", facts, kBase,
                                   "facts_stack_base_model");
    }
}

// ---- Probe-only V2 write/zeroing inference helpers -------------------------

codegen::AbiFacts analyze_v2_write_ok(const char* label,
                                      std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_write_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_write_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_write_ok(const char* label,
                                const codegen::AbiFacts& facts,
                                guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_write_abi_from_facts(facts, function_ea,
                                                       &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_write_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

Diagnostic expect_infer_v2_write_failure(const char* label,
                                         const codegen::AbiFacts& facts,
                                         guest_ea function_ea,
                                         const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_write_abi_from_facts(facts, function_ea, &out,
                                                       &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write inference failure, got "
                     "success\n",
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

void test_v2_write_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0,
        0x89, 0x01, 0x89, 0x41, 0x04, 0x89, 0x41, 0x08,
        0x89, 0x41, 0x0C, 0x5D, 0xC3,
    };

    {
        const codegen::AbiFacts facts = analyze_v2_write_ok("V2 write target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2WriteLeaf);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.memory_writes.size() == 4);
        const abi::GuestAbi inferred =
            infer_v2_write_ok("V2 write target", facts);
        expect_v2_shift_abi(inferred,
                            abi::RegSet::of(abi::Reg::EAX)
                                .with(abi::Reg::ECX));
        // xor flags and the guest memory-write facts are outputs of the body,
        // not parameters or a return value.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_write_ok("V2 write no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));
        codegen::AbiFacts no_memory_writes = facts;
        no_memory_writes.memory_writes.clear();
        const abi::GuestAbi inferred_no_writes =
            infer_v2_write_ok("V2 write no memory-write facts",
                              no_memory_writes);
        CHECK(same_abi(inferred, inferred_no_writes));
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.scope = codegen::AbiFactsScope::V2ShiftLeaf;
        expect_infer_v2_write_failure("V2 write wrong scope", facts, kBase,
                                      "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_write_failure("V2 write entry live-in", facts, kBase,
                                      "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_write_failure("V2 write arg address taken", facts, kBase,
                                      "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.stack_arg_reads.clear();
        expect_infer_v2_write_failure("V2 write zero stack args", facts, kBase,
                                      "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.stack_arg_reads.push_back(facts.stack_arg_reads[0]);
        expect_infer_v2_write_failure("V2 write two stack args", facts, kBase,
                                      "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.stack_arg_reads[0].ebp_disp = 12;
        expect_infer_v2_write_failure("V2 write bad stack slot", facts, kBase,
                                      "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.stack_arg_reads[0].written_before_read = true;
        expect_infer_v2_write_failure("V2 write written-before-read arg", facts,
                                      kBase, "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_write_failure("V2 write tail jump", facts, kBase,
                                      "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 4;
        expect_infer_v2_write_failure("V2 write nonzero ret imm", facts, kBase,
                                      "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.normal_returns.clear();
        expect_infer_v2_write_failure("V2 write no returns", facts, kBase,
                                      "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::ECX);
        expect_infer_v2_write_failure("V2 write exit lacks EAX", facts, kBase,
                                      "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        expect_infer_v2_write_failure("V2 write function_ea zero", facts, 0,
                                      "function_ea");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_write_failure("V2 write frame unknown", facts, kBase,
                                      "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = analyze_v2_write_ok("V2 write baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_write_failure("V2 write stack model", facts, kBase,
                                      "facts_stack_base_model");
    }
}

// ---- Probe-only V2 write-read (stdcall copy) inference helpers ------------

codegen::AbiFacts analyze_v2_write_read_ok(
    const char* label, std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_write_read_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_write_read_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_write_read_ok(const char* label,
                                     const codegen::AbiFacts& facts,
                                     guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_write_read_abi_from_facts(
        facts, function_ea, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_write_read_abi_from_facts failed "
                     "code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

Diagnostic expect_infer_v2_write_read_failure(const char* label,
                                              const codegen::AbiFacts& facts,
                                              guest_ea function_ea,
                                              const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_write_read_abi_from_facts(
        facts, function_ea, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read inference failure, got "
                     "success\n",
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

void test_v2_write_read_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48,
        0x0C, 0x8B, 0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0,
        0x5D, 0xC2, 0x08, 0x00,
    };

    {
        const codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2WriteReadLeaf);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.memory_reads.size() == 1);
        CHECK(facts.memory_writes.size() == 1);
        const abi::GuestAbi inferred =
            infer_v2_write_read_ok("V2 write-read target", facts);
        CHECK(inferred.params_count == 2);
        CHECK(inferred.params.size() == 2);
        if (inferred.params.size() == 2) {
            for (std::size_t i = 0; i < 2; ++i) {
                const abi::GuestParam& p = inferred.params[i];
                CHECK(p.index == i);
                CHECK(p.cls == abi::AbiClass::I32);
                CHECK(p.size == 4);
                CHECK(!p.is_this);
                CHECK(p.loc.kind == abi::Location::Kind::Stack);
                CHECK(p.loc.stack_off == static_cast<u16>(i * 4));
            }
        }
        CHECK(inferred.arg_area_mode == abi::ArgAreaMode::Direct);
        CHECK(inferred.this_unused);
        CHECK(inferred.this_loc.kind == abi::Location::Kind::None);
        CHECK(inferred.ret.kind == abi::RetKind::I32);
        CHECK(inferred.ret.value_cls == abi::AbiClass::I32);
        CHECK(inferred.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(inferred.ret.width_bits == 32);
        CHECK(inferred.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(inferred.cleanup.ret_imm_bytes == 8);
        CHECK(inferred.cleanup.unique_ret);
        CHECK(inferred.cleanup.normal_ret_count == 1);
        CHECK(inferred.writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));

        // Flags are facts only and do not change the inferred ABI.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_write_read_ok("V2 write-read no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.scope = codegen::AbiFactsScope::V2WriteLeaf;
        expect_infer_v2_write_read_failure("V2 write-read wrong scope", facts,
                                           kBase, "facts_scope");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_write_read_failure("V2 write-read entry live-in", facts,
                                           kBase, "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_write_read_failure("V2 write-read arg address taken",
                                           facts, kBase,
                                           "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        codegen::SavedRestored saved;
        saved.reg = abi::Reg::ESI;
        saved.save_ea = kBase + 3;
        saved.restore_eas.push_back(kBase + 18);
        facts.saved_restored.push_back(saved);
        expect_infer_v2_write_read_failure("V2 write-read saved_restored", facts,
                                           kBase, "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.stack_arg_reads.pop_back();
        expect_infer_v2_write_read_failure("V2 write-read one stack arg", facts,
                                           kBase, "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.stack_arg_reads.push_back(facts.stack_arg_reads[0]);
        expect_infer_v2_write_read_failure("V2 write-read three stack args",
                                           facts, kBase,
                                           "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.stack_arg_reads[1].ebp_disp = 16;
        expect_infer_v2_write_read_failure("V2 write-read bad stack slot",
                                           facts, kBase,
                                           "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.stack_arg_reads[0].written_before_read = true;
        expect_infer_v2_write_read_failure("V2 write-read written-before-read",
                                           facts, kBase,
                                           "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.memory_reads.clear();
        expect_infer_v2_write_read_failure("V2 write-read no memory read",
                                           facts, kBase, "facts_memory_reads");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.memory_reads.push_back(facts.memory_reads[0]);
        expect_infer_v2_write_read_failure("V2 write-read two memory reads",
                                           facts, kBase, "facts_memory_reads");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.memory_writes.clear();
        expect_infer_v2_write_read_failure("V2 write-read no memory write",
                                           facts, kBase,
                                           "facts_memory_writes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_write_read_failure("V2 write-read tail jump", facts,
                                           kBase, "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 4;
        expect_infer_v2_write_read_failure("V2 write-read nonzero ret imm",
                                           facts, kBase,
                                           "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.normal_returns.clear();
        expect_infer_v2_write_read_failure("V2 write-read no returns", facts,
                                           kBase, "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::ECX);
        expect_infer_v2_write_read_failure("V2 write-read exit lacks EAX",
                                           facts, kBase, "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.exit_writes = facts.exit_writes.with(abi::Reg::EBX);
        expect_infer_v2_write_read_failure("V2 write-read exit has EBX", facts,
                                           kBase, "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        expect_infer_v2_write_read_failure("V2 write-read function_ea zero",
                                           facts, 0, "function_ea");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_write_read_failure("V2 write-read frame unknown", facts,
                                           kBase, "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_write_read_ok("V2 write-read baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_write_read_failure("V2 write-read stack model", facts,
                                           kBase, "facts_stack_base_model");
    }
}

// ---- Probe-only V2 thiscall inference helpers -----------------------------

codegen::AbiFacts analyze_v2_this_ok(const char* label,
                                     std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_this_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analyze_v2_this_facts failed code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_this_ok(const char* label,
                               const codegen::AbiFacts& facts,
                               guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok =
        abi::infer_v2_this_abi_from_facts(facts, function_ea, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_this_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

Diagnostic expect_infer_v2_this_failure(const char* label,
                                        const codegen::AbiFacts& facts,
                                        guest_ea function_ea,
                                        const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok =
        abi::infer_v2_this_abi_from_facts(facts, function_ea, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this inference failure, got "
                     "success\n",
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

void test_v2_this_inference() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
        0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
        0xC2, 0x08, 0x00,
    };

    {
        const codegen::AbiFacts facts =
            analyze_v2_this_ok("V2 this target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2ThisLeaf);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX)));
        CHECK(facts.memory_writes.size() == 2);
        const abi::GuestAbi inferred = infer_v2_this_ok("V2 this target", facts);
        CHECK(!inferred.this_unused);
        CHECK(inferred.this_loc.kind == abi::Location::Kind::Reg);
        CHECK(inferred.this_loc.reg == abi::Reg::ECX);
        CHECK(inferred.this_loc.reg_hi == abi::Reg::NONE);
        CHECK(inferred.this_loc.reg_width == 32);
        CHECK(inferred.this_loc.stack_off == 0);
        CHECK(inferred.this_loc.size == 4);
        CHECK(inferred.params_count == 3);
        CHECK(inferred.params.size() == 3);
        if (inferred.params.size() == 3) {
            const abi::GuestParam& this_param = inferred.params[0];
            CHECK(this_param.index == 0);
            CHECK(this_param.cls == abi::AbiClass::I32);
            CHECK(this_param.size == 4);
            CHECK(this_param.is_this);
            CHECK(this_param.loc.kind == abi::Location::Kind::Reg);
            CHECK(this_param.loc.reg == abi::Reg::ECX);
            CHECK(this_param.loc.reg_hi == abi::Reg::NONE);
            CHECK(this_param.loc.reg_width == 32);
            CHECK(this_param.loc.size == 4);
            for (std::size_t i = 0; i < 2; ++i) {
                const abi::GuestParam& p = inferred.params[i + 1];
                CHECK(p.index == static_cast<u16>(i + 1));
                CHECK(p.cls == abi::AbiClass::I32);
                CHECK(p.size == 4);
                CHECK(!p.is_this);
                CHECK(p.loc.kind == abi::Location::Kind::Stack);
                CHECK(p.loc.stack_off == static_cast<u16>(i * 4));
            }
        }
        CHECK(inferred.arg_area_mode == abi::ArgAreaMode::Direct);
        CHECK(inferred.ret.kind == abi::RetKind::I32);
        CHECK(inferred.ret.value_cls == abi::AbiClass::I32);
        CHECK(inferred.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(inferred.ret.width_bits == 32);
        CHECK(inferred.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(inferred.cleanup.ret_imm_bytes == 8);
        CHECK(inferred.cleanup.unique_ret);
        CHECK(inferred.cleanup.normal_ret_count == 1);
        CHECK(inferred.writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX)));
        CHECK(!inferred.writes.contains(abi::Reg::ECX));

        // Flags are facts only and do not change the inferred ABI.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_this_ok("V2 this no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));

        // Same-table guard: the thiscall (params[0] this + 2 stack params,
        // params_count=3) and the 2-stack stdcall shape (params_count=2) must
        // not share an AbiId even though both have 2x I32 stack params.
        constexpr ModuleId kTableModule = 2;
        constexpr RootOwnerId kTableOwner = 5;
        ModuleFnDesc desc{};
        desc.ea = kBase;
        desc.module_id = kTableModule;
        desc.root_kind = RootKind::Entry;
        desc.owner = kTableOwner;
        desc.rva = 0x1000;
        abi::CodeRange range;
        range.begin = kBase;
        range.end = kBase + static_cast<guest_ea>(target.size());
        range.module = kTableModule;
        range.role = abi::RangeRole::NormalBody;
        abi::FunctionTable table;
        std::string error;
        CHECK(table.insert(desc, inferred, range, &error));
        CHECK(error.empty());
        const abi::FunctionEntry* this_entry = table.find_by_ea(kBase);
        CHECK(this_entry != nullptr);
        AbiId this_abi_id = abi::kUnknownAbi;
        if (this_entry != nullptr) {
            this_abi_id = this_entry->abi_id;
            CHECK(this_abi_id != abi::kUnknownAbi);
            CHECK(this_entry->abi.params_count == 3);
            CHECK(this_entry->abi.params.size() == 3);
            CHECK(this_entry->abi.params[0].is_this);
            CHECK(this_entry->abi.this_loc.reg == abi::Reg::ECX);
            CHECK(!this_entry->abi.this_unused);
        }
        abi::GuestAbi stdcall_abi = inferred;
        stdcall_abi.params.erase(stdcall_abi.params.begin());
        stdcall_abi.params_count = 2;
        for (std::size_t i = 0; i < stdcall_abi.params.size(); ++i) {
            stdcall_abi.params[i].index = static_cast<u16>(i);
            stdcall_abi.params[i].is_this = false;
        }
        stdcall_abi.this_loc = abi::Location{};
        stdcall_abi.this_unused = true;
        ModuleFnDesc desc2 = desc;
        desc2.ea = kBase + 0x100;
        desc2.rva = 0x1100;
        abi::CodeRange range2 = range;
        range2.begin = desc2.ea;
        range2.end = desc2.ea + static_cast<guest_ea>(target.size());
        CHECK(table.insert(desc2, stdcall_abi, range2, &error));
        CHECK(error.empty());
        const abi::FunctionEntry* stdcall_entry = table.find_by_ea(desc2.ea);
        CHECK(stdcall_entry != nullptr);
        if (stdcall_entry != nullptr) {
            CHECK(stdcall_entry->abi_id != abi::kUnknownAbi);
            CHECK(stdcall_entry->abi_id != this_abi_id);
            CHECK(stdcall_entry->abi.params_count == 2);
            CHECK(!stdcall_entry->abi.params[0].is_this);
        }
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.scope = codegen::AbiFactsScope::V2WriteReadLeaf;
        expect_infer_v2_this_failure("V2 this wrong scope", facts, kBase,
                                     "facts_scope");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.entry_live_in = abi::RegSet{};
        expect_infer_v2_this_failure("V2 this missing this", facts, kBase,
                                     "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.entry_live_in = facts.entry_live_in.with(abi::Reg::EBX);
        expect_infer_v2_this_failure("V2 this extra EBX live-in", facts, kBase,
                                     "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_this_failure("V2 this wrong this reg", facts, kBase,
                                     "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_this_failure("V2 this arg address taken", facts, kBase,
                                     "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        codegen::SavedRestored saved;
        saved.reg = abi::Reg::ESI;
        saved.save_ea = kBase + 3;
        saved.restore_eas.push_back(kBase + 18);
        facts.saved_restored.push_back(saved);
        expect_infer_v2_this_failure("V2 this saved_restored", facts, kBase,
                                     "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.stack_arg_reads.pop_back();
        expect_infer_v2_this_failure("V2 this one stack arg", facts, kBase,
                                     "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.stack_arg_reads.push_back(facts.stack_arg_reads[0]);
        expect_infer_v2_this_failure("V2 this three stack args", facts, kBase,
                                     "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.stack_arg_reads[1].ebp_disp = 16;
        expect_infer_v2_this_failure("V2 this bad stack slot", facts, kBase,
                                     "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.stack_arg_reads[0].written_before_read = true;
        expect_infer_v2_this_failure("V2 this written-before-read", facts, kBase,
                                     "facts_stack_arg_slots");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        codegen::MemoryRead read;
        read.ea = kBase + 3;
        read.base = abi::Reg::ECX;
        read.disp = 0;
        read.width_bits = 32;
        facts.memory_reads.push_back(read);
        expect_infer_v2_this_failure("V2 this memory read present", facts,
                                     kBase, "facts_memory_reads");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.memory_writes.pop_back();
        expect_infer_v2_this_failure("V2 this one memory write", facts, kBase,
                                     "facts_memory_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.memory_writes.push_back(facts.memory_writes[0]);
        expect_infer_v2_this_failure("V2 this three memory writes", facts,
                                     kBase, "facts_memory_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.memory_writes[0].base = abi::Reg::EDX;
        expect_infer_v2_this_failure("V2 this write base EDX", facts, kBase,
                                     "facts_memory_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.memory_writes[0].width_bits = 16;
        expect_infer_v2_this_failure("V2 this 16-bit write", facts, kBase,
                                     "facts_memory_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_this_failure("V2 this tail jump", facts, kBase,
                                     "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 4;
        expect_infer_v2_this_failure("V2 this ret imm 4", facts, kBase,
                                     "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.normal_returns.clear();
        expect_infer_v2_this_failure("V2 this no returns", facts, kBase,
                                     "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_v2_this_failure("V2 this exit lacks EAX", facts, kBase,
                                     "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.exit_writes = facts.exit_writes.with(abi::Reg::EBX);
        expect_infer_v2_this_failure("V2 this exit has EBX", facts, kBase,
                                     "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        expect_infer_v2_this_failure("V2 this function_ea zero", facts, 0,
                                     "function_ea");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_this_failure("V2 this frame unknown", facts, kBase,
                                     "facts_frame_unknown");
    }
    {
        codegen::AbiFacts facts = analyze_v2_this_ok("V2 this baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::NoStackAccess;
        expect_infer_v2_this_failure("V2 this stack model", facts, kBase,
                                     "facts_stack_base_model");
    }
}

// ---- Probe-only V2 fastcall inference helpers -----------------------------

codegen::AbiFacts analyze_v2_fastcall_ok(const char* label,
                                         std::initializer_list<u8> bytes) {
    codegen::AbiFacts facts;
    Diagnostic diagnostic;
    const std::vector<u8> code(bytes.begin(), bytes.end());
    if (!codegen::analyze_v2_fastcall_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &facts,
            &diagnostic)) {
        std::fprintf(
            stderr,
            "FAIL %s: analyze_v2_fastcall_facts failed code=%s reason=%s\n",
            label, diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
    }
    return facts;
}

abi::GuestAbi infer_v2_fastcall_ok(const char* label,
                                   const codegen::AbiFacts& facts,
                                   guest_ea function_ea = kBase) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic = sentinel_diagnostic();
    const bool ok = abi::infer_v2_fastcall_abi_from_facts(facts, function_ea,
                                                         &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: infer_v2_fastcall_abi_from_facts failed code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(same_diagnostic(diagnostic, sentinel_diagnostic()));
    return out;
}

Diagnostic expect_infer_v2_fastcall_failure(const char* label,
                                            const codegen::AbiFacts& facts,
                                            guest_ea function_ea,
                                            const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    Diagnostic diagnostic;
    const bool ok = abi::infer_v2_fastcall_abi_from_facts(
        facts, function_ea, &out, &diagnostic);
    if (ok) {
        std::fprintf(
            stderr,
            "FAIL %s: expected V2 fastcall inference failure, got success\n",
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
    CHECK(diagnostic.form.has_value());
    if (diagnostic.form.has_value()) {
        CHECK(!diagnostic.form->empty());
        if (expected_form != nullptr) {
            if (*diagnostic.form != expected_form) {
                std::fprintf(stderr, "FAIL %s: expected form '%s', got '%s'\n",
                             label, expected_form, diagnostic.form->c_str());
                ++g_failures;
            }
            CHECK(*diagnostic.form == expected_form);
        }
    }
    CHECK(!diagnostic.reason.empty());
    CHECK(same_abi(out, sentinel_abi()));
    return diagnostic;
}

void test_v2_fastcall_inference() {
    const std::initializer_list<u8> target = {
        0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83,
        0xE2, 0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5, 0xC3,
    };

    {
        const codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall target", target);
        CHECK(facts.scope == codegen::AbiFactsScope::V2FastcallLeaf);
        CHECK(facts.stack_base_model == codegen::StackBaseModel::NoStackAccess);
        CHECK(!facts.frame_unknown);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.flags_read == codegen::kFlagZf);
        const abi::GuestAbi inferred =
            infer_v2_fastcall_ok("V2 fastcall target", facts);
        // The target reads ECX at entry (entry_live_in == {ECX}), so the
        // design's target property this_unused is false (B2). This is the
        // probe-only single Register ECX equivalence class, not a
        // fastcall-vs-thiscall classification.
        CHECK(!inferred.this_unused);
        CHECK(inferred.this_loc.kind == abi::Location::Kind::None);
        CHECK(inferred.params_count == 1);
        CHECK(inferred.params.size() == 1);
        if (inferred.params.size() == 1) {
            const abi::GuestParam& p = inferred.params[0];
            CHECK(p.index == 0);
            CHECK(p.cls == abi::AbiClass::I32);
            CHECK(p.size == 4);
            CHECK(!p.is_this);
            CHECK(p.loc.kind == abi::Location::Kind::Reg);
            CHECK(p.loc.reg == abi::Reg::ECX);
            CHECK(p.loc.reg_hi == abi::Reg::NONE);
            CHECK(p.loc.reg_width == 32);
            CHECK(p.loc.stack_off == 0);
            CHECK(p.loc.size == 4);
        }
        CHECK(inferred.arg_area_mode == abi::ArgAreaMode::Direct);
        CHECK(inferred.ret.kind == abi::RetKind::I32);
        CHECK(inferred.ret.value_cls == abi::AbiClass::I32);
        CHECK(inferred.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(inferred.ret.width_bits == 32);
        CHECK(inferred.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(inferred.cleanup.ret_imm_bytes == 0);
        CHECK(inferred.cleanup.unique_ret);
        CHECK(inferred.cleanup.normal_ret_count == 1);
        CHECK(inferred.writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));

        // Flags are facts only and do not change the inferred ABI.
        codegen::AbiFacts no_flags = facts;
        no_flags.flags_written = 0;
        no_flags.flags_read = 0;
        const abi::GuestAbi inferred_no_flags =
            infer_v2_fastcall_ok("V2 fastcall no flags", no_flags);
        CHECK(same_abi(inferred, inferred_no_flags));

        // Same-table guard: the probe-only single-ECX shape is the unified
        // representation for a single-argument fastcall and a zero-stack
        // thiscall. Its 0-stack thiscall-equivalent metadata form (same
        // single-ECX params, this_unused=false, informational this_loc
        // Register ECX) must share the AbiId (allowed same); a 2-stack
        // thiscall (0x4D49E0-like) and a 2-stack stdcall (0x4D1820-like) must
        // remain different.
        constexpr ModuleId kTableModule = 2;
        constexpr RootOwnerId kTableOwner = 5;
        auto make_desc = [](guest_ea ea, u32 rva) {
            ModuleFnDesc desc{};
            desc.ea = ea;
            desc.module_id = kTableModule;
            desc.root_kind = RootKind::Entry;
            desc.owner = kTableOwner;
            desc.rva = rva;
            return desc;
        };
        auto make_range = [](guest_ea ea) {
            abi::CodeRange range;
            range.begin = ea;
            range.end = ea + 18u;
            range.module = kTableModule;
            range.role = abi::RangeRole::NormalBody;
            return range;
        };
        abi::FunctionTable table;
        std::string error;
        ModuleFnDesc desc_fast = make_desc(kBase, 0x1000);
        CHECK(table.insert(desc_fast, inferred, make_range(kBase), &error));
        CHECK(error.empty());
        const abi::FunctionEntry* fast_entry = table.find_by_ea(kBase);
        CHECK(fast_entry != nullptr);
        AbiId fast_abi_id = abi::kUnknownAbi;
        if (fast_entry != nullptr) {
            fast_abi_id = fast_entry->abi_id;
            CHECK(fast_abi_id != abi::kUnknownAbi);
            CHECK(fast_entry->abi.params_count == 1);
            CHECK(fast_entry->abi.params.size() == 1);
            CHECK(!fast_entry->abi.params[0].is_this);
            CHECK(fast_entry->abi.params[0].loc.kind ==
                  abi::Location::Kind::Reg);
            CHECK(fast_entry->abi.params[0].loc.reg == abi::Reg::ECX);
            CHECK(!fast_entry->abi.this_unused);
            CHECK(fast_entry->abi.this_loc.kind == abi::Location::Kind::None);
        }

        // 0-stack thiscall-equivalent metadata: same single-ECX params
        // (is_this=false), this_unused=false, informational this_loc ECX.
        abi::GuestAbi zero_stack_thiscall_equiv = inferred;
        zero_stack_thiscall_equiv.id = abi::kUnknownAbi;
        zero_stack_thiscall_equiv.this_loc.kind = abi::Location::Kind::Reg;
        zero_stack_thiscall_equiv.this_loc.reg = abi::Reg::ECX;
        zero_stack_thiscall_equiv.this_loc.reg_hi = abi::Reg::NONE;
        zero_stack_thiscall_equiv.this_loc.reg_width = 32;
        zero_stack_thiscall_equiv.this_loc.stack_off = 0;
        zero_stack_thiscall_equiv.this_loc.size = 4;
        zero_stack_thiscall_equiv.this_unused = false;
        constexpr guest_ea kEquivEa = kBase + 0x100u;
        CHECK(table.insert(make_desc(kEquivEa, 0x1100),
                           zero_stack_thiscall_equiv, make_range(kEquivEa),
                           &error));
        CHECK(error.empty());
        const abi::FunctionEntry* equiv_entry = table.find_by_ea(kEquivEa);
        CHECK(equiv_entry != nullptr);
        AbiId equiv_abi_id = abi::kUnknownAbi;
        if (equiv_entry != nullptr) {
            equiv_abi_id = equiv_entry->abi_id;
            CHECK(equiv_abi_id == fast_abi_id);
            CHECK(!equiv_entry->abi.params[0].is_this);
            CHECK(!equiv_entry->abi.this_unused);
        }

        // 2-stack thiscall shape (0x4D49E0-like): ECX this + two I32 stack
        // params, params_count=3, Callee/8. It must differ from the unified
        // single-ECX shape and from the 2-stack stdcall shape.
        abi::GuestAbi two_stack_thiscall_abi = inferred;
        two_stack_thiscall_abi.id = abi::kUnknownAbi;
        two_stack_thiscall_abi.params_count = 3;
        two_stack_thiscall_abi.params.clear();
        {
            abi::GuestParam this_param;
            this_param.index = 0;
            this_param.cls = abi::AbiClass::I32;
            this_param.size = 4;
            this_param.loc.kind = abi::Location::Kind::Reg;
            this_param.loc.reg = abi::Reg::ECX;
            this_param.loc.reg_hi = abi::Reg::NONE;
            this_param.loc.reg_width = 32;
            this_param.loc.stack_off = 0;
            this_param.loc.size = 4;
            this_param.is_this = true;
            two_stack_thiscall_abi.params.push_back(this_param);
            for (std::size_t i = 0; i < 2; ++i) {
                abi::GuestParam p;
                p.index = static_cast<u16>(i + 1);
                p.cls = abi::AbiClass::I32;
                p.size = 4;
                p.loc.kind = abi::Location::Kind::Stack;
                p.loc.stack_off = static_cast<u16>(i * 4);
                p.loc.size = 4;
                p.is_this = false;
                two_stack_thiscall_abi.params.push_back(p);
            }
        }
        two_stack_thiscall_abi.this_loc.kind = abi::Location::Kind::Reg;
        two_stack_thiscall_abi.this_loc.reg = abi::Reg::ECX;
        two_stack_thiscall_abi.this_loc.reg_hi = abi::Reg::NONE;
        two_stack_thiscall_abi.this_loc.reg_width = 32;
        two_stack_thiscall_abi.this_loc.stack_off = 0;
        two_stack_thiscall_abi.this_loc.size = 4;
        two_stack_thiscall_abi.this_unused = false;
        two_stack_thiscall_abi.cleanup.owner = abi::CleanupOwner::Callee;
        two_stack_thiscall_abi.cleanup.ret_imm_bytes = 8;
        constexpr guest_ea kTwoStackThisEa = kBase + 0x200u;
        CHECK(table.insert(make_desc(kTwoStackThisEa, 0x1200),
                           two_stack_thiscall_abi, make_range(kTwoStackThisEa),
                           &error));
        CHECK(error.empty());
        const abi::FunctionEntry* two_stack_this_entry =
            table.find_by_ea(kTwoStackThisEa);
        CHECK(two_stack_this_entry != nullptr);
        AbiId two_stack_this_abi_id = abi::kUnknownAbi;
        if (two_stack_this_entry != nullptr) {
            two_stack_this_abi_id = two_stack_this_entry->abi_id;
            CHECK(two_stack_this_abi_id != abi::kUnknownAbi);
            CHECK(two_stack_this_abi_id != fast_abi_id);
            CHECK(two_stack_this_entry->abi.params_count == 3);
            CHECK(two_stack_this_entry->abi.params[0].is_this);
        }

        abi::GuestAbi stdcall_abi = inferred;
        stdcall_abi.id = abi::kUnknownAbi;
        stdcall_abi.params_count = 2;
        stdcall_abi.params.clear();
        for (std::size_t i = 0; i < 2; ++i) {
            abi::GuestParam p;
            p.index = static_cast<u16>(i);
            p.cls = abi::AbiClass::I32;
            p.size = 4;
            p.loc.kind = abi::Location::Kind::Stack;
            p.loc.reg = abi::Reg::NONE;
            p.loc.reg_hi = abi::Reg::NONE;
            p.loc.reg_width = 32;
            p.loc.stack_off = static_cast<u16>(i * 4);
            p.loc.size = 4;
            p.is_this = false;
            stdcall_abi.params.push_back(p);
        }
        stdcall_abi.this_loc = abi::Location{};
        stdcall_abi.this_unused = true;
        stdcall_abi.cleanup.owner = abi::CleanupOwner::Callee;
        stdcall_abi.cleanup.ret_imm_bytes = 8;
        constexpr guest_ea kStdcallEa = kBase + 0x300u;
        CHECK(table.insert(make_desc(kStdcallEa, 0x1300), stdcall_abi,
                           make_range(kStdcallEa), &error));
        CHECK(error.empty());
        const abi::FunctionEntry* stdcall_entry =
            table.find_by_ea(kStdcallEa);
        CHECK(stdcall_entry != nullptr);
        AbiId stdcall_abi_id = abi::kUnknownAbi;
        if (stdcall_entry != nullptr) {
            stdcall_abi_id = stdcall_entry->abi_id;
            CHECK(stdcall_abi_id != abi::kUnknownAbi);
            CHECK(stdcall_abi_id != fast_abi_id);
            CHECK(stdcall_abi_id != two_stack_this_abi_id);
            CHECK(stdcall_entry->abi.params_count == 2);
            CHECK(!stdcall_entry->abi.params[0].is_this);
            CHECK(stdcall_entry->abi.params[0].loc.kind ==
                  abi::Location::Kind::Stack);
        }
        CHECK(fast_abi_id != abi::kUnknownAbi);
        CHECK(equiv_abi_id == fast_abi_id);
        CHECK(two_stack_this_abi_id != abi::kUnknownAbi);
        CHECK(stdcall_abi_id != abi::kUnknownAbi);
    }

    // Positive: the 12-byte bit-length target with `inc eax` infers the same
    // single-ECX parameter shape; its writes are the facts' EAX+ECX (the
    // target does not touch EDX), and is_this=false/this_unused=false hold.
    {
        const std::initializer_list<u8> bitlength = {
            0x33, 0xC0, 0x85, 0xC9, 0x74, 0x05, 0x40,
            0xD1, 0xE9, 0x75, 0xFB, 0xC3,
        };
        const codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall bit-length target", bitlength);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.flags_read == codegen::kFlagZf);
        const abi::GuestAbi inferred =
            infer_v2_fastcall_ok("V2 fastcall bit-length target", facts);
        CHECK(!inferred.this_unused);
        CHECK(inferred.this_loc.kind == abi::Location::Kind::None);
        CHECK(inferred.params_count == 1);
        CHECK(inferred.params.size() == 1);
        if (inferred.params.size() == 1) {
            const abi::GuestParam& p = inferred.params[0];
            CHECK(p.index == 0);
            CHECK(p.cls == abi::AbiClass::I32);
            CHECK(p.size == 4);
            CHECK(!p.is_this);
            CHECK(p.loc.kind == abi::Location::Kind::Reg);
            CHECK(p.loc.reg == abi::Reg::ECX);
            CHECK(p.loc.reg_width == 32);
            CHECK(p.loc.size == 4);
        }
        CHECK(inferred.ret.kind == abi::RetKind::I32);
        CHECK(inferred.ret.regs == abi::RegSet::of(abi::Reg::EAX));
        CHECK(inferred.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(inferred.cleanup.ret_imm_bytes == 0);
        CHECK(inferred.writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.scope = codegen::AbiFactsScope::V2ThisLeaf;
        expect_infer_v2_fastcall_failure("V2 fastcall wrong scope", facts,
                                         kBase, "facts_scope");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.entry_live_in = abi::RegSet{};
        expect_infer_v2_fastcall_failure("V2 fastcall missing ECX", facts,
                                         kBase, "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.entry_live_in = facts.entry_live_in.with(abi::Reg::EBX);
        expect_infer_v2_fastcall_failure("V2 fastcall extra EBX live-in", facts,
                                         kBase, "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.entry_live_in = abi::RegSet::of(abi::Reg::EAX);
        expect_infer_v2_fastcall_failure("V2 fastcall wrong live-in reg",
                                         facts, kBase, "facts_entry_live_in");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.arg_address_taken.push_back(kBase + 8);
        expect_infer_v2_fastcall_failure("V2 fastcall arg address taken", facts,
                                         kBase, "facts_arg_address_taken");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        codegen::SavedRestored saved;
        saved.reg = abi::Reg::ESI;
        saved.save_ea = kBase + 3;
        saved.restore_eas.push_back(kBase + 18);
        facts.saved_restored.push_back(saved);
        expect_infer_v2_fastcall_failure("V2 fastcall saved_restored", facts,
                                         kBase, "facts_saved_restored");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        codegen::StackArgRead read;
        read.ebp_relative = true;
        read.ebp_disp = 8;
        read.width_bits = 32;
        facts.stack_arg_reads.push_back(read);
        expect_infer_v2_fastcall_failure("V2 fastcall stack arg present", facts,
                                         kBase, "facts_stack_arg_reads");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        codegen::MemoryRead read;
        read.ea = kBase + 3;
        read.base = abi::Reg::ECX;
        read.disp = 0;
        read.width_bits = 32;
        facts.memory_reads.push_back(read);
        expect_infer_v2_fastcall_failure("V2 fastcall memory read present",
                                         facts, kBase, "facts_memory");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        codegen::MemoryWrite write;
        write.ea = kBase + 3;
        write.base = abi::Reg::ECX;
        write.disp = 0;
        write.width_bits = 32;
        facts.memory_writes.push_back(write);
        expect_infer_v2_fastcall_failure("V2 fastcall memory write present",
                                         facts, kBase, "facts_memory");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.normal_returns[0].tail_jump = true;
        expect_infer_v2_fastcall_failure("V2 fastcall tail jump", facts, kBase,
                                         "facts_tail_jump");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.normal_returns[0].ret_imm_bytes = 4;
        expect_infer_v2_fastcall_failure("V2 fastcall ret imm 4", facts, kBase,
                                         "facts_ret_imm_bytes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.normal_returns.clear();
        expect_infer_v2_fastcall_failure("V2 fastcall no returns", facts,
                                         kBase, "facts_normal_returns");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.exit_writes = abi::RegSet::of(abi::Reg::EDX);
        expect_infer_v2_fastcall_failure("V2 fastcall exit lacks EAX", facts,
                                         kBase, "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.exit_writes = facts.exit_writes.with(abi::Reg::EBX);
        expect_infer_v2_fastcall_failure("V2 fastcall exit has EBX", facts,
                                         kBase, "facts_exit_writes");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        expect_infer_v2_fastcall_failure("V2 fastcall function_ea zero", facts,
                                         0, "function_ea");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::EbpFrame;
        facts.frame_unknown = false;
        expect_infer_v2_fastcall_failure("V2 fastcall stack model", facts,
                                         kBase, "facts_stack_base_model");
    }
    {
        codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        facts.stack_base_model = codegen::StackBaseModel::Unknown;
        facts.frame_unknown = true;
        expect_infer_v2_fastcall_failure("V2 fastcall frame unknown", facts,
                                         kBase, "facts_frame_unknown");
    }
    {
        const codegen::AbiFacts facts =
            analyze_v2_fastcall_ok("V2 fastcall baseline", target);
        Diagnostic diagnostic;
        const bool ok = abi::infer_v2_fastcall_abi_from_facts(
            facts, kBase, nullptr, &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.code == kCodeAbiMissing);
    }
}


}  // namespace

int main() {
    test_mov_add_ret();
    test_zeroing_idiom();
    test_other_gpr_writes_are_not_parameters_or_i64();
    test_plain_ret_and_nonzero_ret_imm_rejected();
    test_03_facts_negative_cases();
    test_manual_negative_facts();
    test_out_null_and_null_diagnostic();
    test_function_ea_is_diagnostic_only();
    test_function_table_insert();
    test_v2_inference();
    test_v2_memory_inference();
    test_v2_flag_inference();
    test_v2_i64_inference();
    test_v2_shift_inference();
    test_v2_fp_inference();
    test_v2_write_inference();
    test_v2_write_read_inference();
    test_v2_this_inference();
    test_v2_fastcall_inference();

    std::printf("abi inference probe: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
