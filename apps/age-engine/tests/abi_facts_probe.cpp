// Module 03 S1b probe: V1 straight-line leaf AbiFacts machine facts.
//
// All inputs are hand-written x86-32 byte sequences. Expected facts are derived
// from the V1 closed table, the Intel SDM register/ret semantics, and
// src/codegen/abi_facts.h, never from the game, saves, corpus listings, or the
// old emulator. This probe checks the analysis library only; it does not build
// a GuestAbi, infer an ABI, discover functions, or emit code.

#include "abi/abi_model.h"
#include "codegen/abi_facts.h"
#include "codegen/classify.h"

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

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using codegen::AbiFacts;
using codegen::AbiFactsScope;
using codegen::NormalReturn;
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

constexpr guest_ea kBase = 0x401000;

const char* kCodeDecode = codegen::kDiagCodeDecodeError;
const char* kCodeOpUnclassified = codegen::kDiagCodeOpUnclassified;
const char* kCodeForm = codegen::kDiagCodeFormUnsupported;
const char* kCodeEsp = codegen::kDiagCodeEspUnsupported;
const char* kCodeLayout = "gen.layout_mismatch";

bool call_analyze(std::initializer_list<u8> bytes, guest_ea code_base,
                  guest_ea function_ea, AbiFacts* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_leaf_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts sentinel_facts() {
    AbiFacts facts;
    facts.scope = AbiFactsScope::V1StraightLineLeaf;
    facts.entry_live_in = abi::RegSet::of(abi::Reg::EDX);
    facts.exit_writes = abi::RegSet::of(abi::Reg::ESI);
    NormalReturn normal_return;
    normal_return.ea = 0xDEADBEEFu;
    normal_return.ret_imm_bytes = 0x1234;
    normal_return.tail_jump = true;
    facts.normal_returns.push_back(normal_return);
    facts.stack_base_model = StackBaseModel::Unknown;
    facts.frame_unknown = true;
    StackArgRead stack_read;
    stack_read.address = 0x12345678u;
    stack_read.width_bits = 32;
    stack_read.written_before_read = true;
    stack_read.byval_copy = true;
    stack_read.object_field = true;
    facts.stack_arg_reads.push_back(stack_read);
    facts.arg_address_taken.push_back(0x87654321u);
    return facts;
}

bool same_facts(const AbiFacts& lhs, const AbiFacts& rhs) {
    return lhs.scope == rhs.scope &&
           lhs.entry_live_in == rhs.entry_live_in &&
           lhs.exit_writes == rhs.exit_writes &&
           lhs.normal_returns == rhs.normal_returns &&
           lhs.stack_base_model == rhs.stack_base_model &&
           lhs.frame_unknown == rhs.frame_unknown &&
           lhs.stack_arg_reads == rhs.stack_arg_reads &&
           lhs.arg_address_taken == rhs.arg_address_taken;
}

AbiFacts expect_ok(const char* label, std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok = call_analyze(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected success, got code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    // On success the diagnostic is left untouched.
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V1StraightLineLeaf);
    CHECK(out.stack_arg_reads.empty());
    CHECK(out.arg_address_taken.empty());
    CHECK(out.normal_returns.size() == 1);
    return out;
}

void expect_no_stack_facts(const AbiFacts& facts) {
    CHECK(facts.stack_base_model == StackBaseModel::NoStackAccess);
    CHECK(!facts.frame_unknown);
}

void expect_unknown_frame_facts(const AbiFacts& facts) {
    CHECK(facts.stack_base_model == StackBaseModel::Unknown);
    CHECK(facts.frame_unknown);
}

Diagnostic expect_failure(const char* label,
                          std::initializer_list<u8> bytes,
                          guest_ea code_base, guest_ea function_ea,
                          const char* expected_code,
                          std::optional<guest_ea> expected_insn_ea,
                          const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok =
        call_analyze(bytes, code_base, function_ea, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected failure code=%s, but analysis "
                             "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    // Failure must not leave partial facts.
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == function_ea);
    }
    CHECK(diagnostic.form.has_value());
    if (diagnostic.form.has_value()) {
        CHECK(!diagnostic.form->empty());
    }
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) !=
              std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    } else {
        CHECK(!diagnostic.insn_ea.has_value());
    }
    return diagnostic;
}

}  // namespace

int main() {
    // Default-constructed facts are explicitly Unanalyzed.
    {
        AbiFacts fresh;
        CHECK(fresh.scope == AbiFactsScope::Unanalyzed);
        CHECK(fresh.stack_base_model == StackBaseModel::Unknown);
        CHECK(fresh.frame_unknown);
    }

    // A default out is fully filled on success.
    {
        AbiFacts out;
        Diagnostic diagnostic;
        const std::vector<u8> code{0xC3};
        const bool ok = codegen::analyze_leaf_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &out,
            &diagnostic);
        CHECK(ok);
        CHECK(out.scope == AbiFactsScope::V1StraightLineLeaf);
        expect_no_stack_facts(out);
    }

    // mov eax,7; add eax,8; ret
    {
        const AbiFacts facts =
            expect_ok("mov eax,7; add eax,8; ret",
                      {0xB8, 0x07, 0x00, 0x00, 0x00, 0x83, 0xC0, 0x08, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            const NormalReturn& ret = facts.normal_returns.front();
            CHECK(ret.ea == kBase + 8);
            CHECK(ret.ret_imm_bytes == 0);
            CHECK(!ret.tail_jump);
        }
    }

    // mov ecx,1; mov eax,ecx; ret
    {
        const AbiFacts facts =
            expect_ok("mov ecx,1; mov eax,ecx; ret",
                      {0xB9, 0x01, 0x00, 0x00, 0x00, 0x89, 0xC8, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            CHECK(facts.normal_returns.front().ea == kBase + 7);
        }
    }

    // add eax,1; ret — reading EAX before a write is a live-in fact, not a
    // failure.
    {
        const AbiFacts facts =
            expect_ok("add eax,1; ret", {0x83, 0xC0, 0x01, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            CHECK(facts.normal_returns.front().ea == kBase + 3);
        }
    }

    // mov eax,ecx; ret — source live-in, destination write.
    {
        const AbiFacts facts =
            expect_ok("mov eax,ecx; ret", {0x89, 0xC8, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }

    // EDX write / read coverage.
    {
        const AbiFacts facts =
            expect_ok("mov edx,1; ret",
                      {0xBA, 0x01, 0x00, 0x00, 0x00, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EDX));
    }
    {
        const AbiFacts facts =
            expect_ok("mov eax,edx; ret", {0x89, 0xD0, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EDX));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }

    // mov ebx,7; ret — EBX is a recorded analysis fact even though the codegen
    // V1 leaf write restriction only allows EAX/ECX/EDX.
    {
        const AbiFacts facts =
            expect_ok("mov ebx,7; ret",
                      {0xBB, 0x07, 0x00, 0x00, 0x00, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EBX));
        CHECK(!facts.exit_writes.contains(abi::Reg::EAX));
    }

    // mov esi,edi; ret — non-return-register live-in and write.
    {
        const AbiFacts facts =
            expect_ok("mov esi,edi; ret", {0x89, 0xFE, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EDI));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::ESI));
    }

    // add ebx,edi; ret — read-modify-write reads the destination before write.
    {
        const AbiFacts facts =
            expect_ok("add ebx,edi; ret", {0x01, 0xFB, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in ==
              (abi::RegSet::of(abi::Reg::EBX).with(abi::Reg::EDI)));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EBX));
    }

    // sub/and/or value forms.
    {
        const AbiFacts facts =
            expect_ok("sub eax,1; ret", {0x83, 0xE8, 0x01, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }
    {
        const AbiFacts facts =
            expect_ok("and eax,ecx; ret", {0x21, 0xC8, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }
    {
        const AbiFacts facts =
            expect_ok("or eax,ecx; ret", {0x09, 0xC8, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }

    // xor eax,ecx; ret — different registers still read both sides.
    {
        const AbiFacts facts =
            expect_ok("xor eax,ecx; ret", {0x31, 0xC8, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }

    // and eax,eax is not a zeroing idiom; it still reads EAX.
    {
        const AbiFacts facts =
            expect_ok("and eax,eax; ret", {0x21, 0xC0, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }

    // Zeroing idioms: xor r,r and sub r,r read neither operand and only write
    // the destination; they must not add the GPR to entry_live_in.
    {
        const AbiFacts facts =
            expect_ok("xor eax,eax; ret", {0x31, 0xC0, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }
    {
        const AbiFacts facts =
            expect_ok("sub edi,edi; ret", {0x29, 0xFF, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EDI));
        CHECK(!facts.exit_writes.contains(abi::Reg::EAX));
    }
    {
        const AbiFacts facts =
            expect_ok("sub eax,eax; ret", {0x29, 0xC0, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
    }

    // Structural prologue/epilogue: push ebp; mov ebp,esp; sub esp,8;
    // mov eax,1; mov esp,ebp; pop ebp; ret
    {
        const AbiFacts facts = expect_ok(
            "structural prologue/epilogue",
            {0x55, 0x89, 0xE5, 0x83, 0xEC, 0x08, 0xB8, 0x01, 0x00, 0x00,
             0x00, 0x89, 0xEC, 0x5D, 0xC3});
        expect_unknown_frame_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(!facts.entry_live_in.contains(abi::Reg::ESP));
        CHECK(!facts.entry_live_in.contains(abi::Reg::EBP));
        CHECK(!facts.exit_writes.contains(abi::Reg::ESP));
        CHECK(!facts.exit_writes.contains(abi::Reg::EBP));
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            CHECK(facts.normal_returns.front().ea == kBase + 14);
        }
    }

    // Structural leave epilogue: push ebp; mov ebp,esp; mov eax,1; leave; ret
    {
        const AbiFacts facts =
            expect_ok("structural leave epilogue",
                      {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC9,
                       0xC3});
        expect_unknown_frame_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(!facts.entry_live_in.contains(abi::Reg::ESP));
        CHECK(!facts.entry_live_in.contains(abi::Reg::EBP));
        CHECK(!facts.exit_writes.contains(abi::Reg::ESP));
        CHECK(!facts.exit_writes.contains(abi::Reg::EBP));
    }

    // nop; mov eax,1; ret
    {
        const AbiFacts facts =
            expect_ok("nop; mov eax,1; ret",
                      {0x90, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            CHECK(facts.normal_returns.front().ea == kBase + 6);
        }
    }

    // ret imm16 records ret_imm_bytes.
    {
        const AbiFacts facts =
            expect_ok("mov eax,1; ret 8",
                      {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC2, 0x08, 0x00});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            const NormalReturn& ret = facts.normal_returns.front();
            CHECK(ret.ea == kBase + 5);
            CHECK(ret.ret_imm_bytes == 8);
            CHECK(!ret.tail_jump);
        }
    }

    // A bare ret is a valid straight-line leaf with empty register facts and
    // is not a structural frame form.
    {
        const AbiFacts facts = expect_ok("ret", {0xC3});
        expect_no_stack_facts(facts);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes.mask() == 0);
        CHECK(facts.normal_returns.size() == 1);
        if (!facts.normal_returns.empty()) {
            CHECK(facts.normal_returns.front().ea == kBase);
        }
    }

    // Negative: direct branch after a value instruction.
    expect_failure("jmp rel8 branch",
                   {0xB8, 0x01, 0x00, 0x00, 0x00, 0xEB, 0x00, 0xC3}, kBase,
                   kBase, kCodeForm, kBase + 5, "S1b AbiFacts");
    expect_failure("jcc rel8 branch", {0x74, 0x00, 0xC3}, kBase, kBase,
                   kCodeForm, kBase, "S1b AbiFacts");
    expect_failure("cmp", {0x83, 0xF8, 0x01, 0xC3}, kBase, kBase, kCodeForm,
                   kBase, "S1b AbiFacts");
    expect_failure("test", {0x85, 0xC0, 0xC3}, kBase, kBase, kCodeForm, kBase,
                   "S1b AbiFacts");
    expect_failure("call rel32", {0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3}, kBase,
                   kBase, kCodeOpUnclassified, kBase);
    expect_failure("memory operand", {0x8B, 0x03, 0xC3}, kBase, kBase,
                   kCodeForm, kBase);
    expect_failure("narrow register", {0x88, 0xD8, 0xC3}, kBase, kBase,
                   kCodeForm, kBase);
    expect_failure("16-bit mov", {0x66, 0x89, 0xC8, 0xC3}, kBase, kBase,
                   kCodeForm, kBase);
    expect_failure("x87 fadd", {0xD8, 0xC1, 0xC3}, kBase, kBase,
                   kCodeOpUnclassified, kBase);
    expect_failure("SSE xorps", {0x0F, 0x57, 0xC0, 0xC3}, kBase, kBase,
                   kCodeOpUnclassified, kBase);
    expect_failure("MMX paddb", {0x0F, 0xFC, 0xC1, 0xC3}, kBase, kBase,
                   kCodeOpUnclassified, kBase);
    expect_failure("int3", {0xCC, 0xC3}, kBase, kBase,
                   kCodeOpUnclassified, kBase);
    expect_failure("multi-byte nop", {0x0F, 0x1F, 0x00, 0xC3}, kBase, kBase,
                   kCodeForm, kBase);
    expect_failure("rep ret", {0xF3, 0xC3}, kBase, kBase, kCodeForm, kBase);
    expect_failure("lock add", {0xF0, 0x01, 0x00, 0xC3}, kBase, kBase,
                   kCodeForm, kBase);
    expect_failure("segment override", {0x64, 0x8B, 0x03, 0xC3}, kBase, kBase,
                   kCodeForm, kBase);
    expect_failure("push ebx", {0x53, 0xC3}, kBase, kBase, kCodeForm, kBase);
    expect_failure("pop ebx", {0x5B, 0xC3}, kBase, kBase, kCodeForm, kBase);
    expect_failure("and esp,-16", {0x83, 0xE4, 0xF0, 0xC3}, kBase, kBase,
                   kCodeEsp, kBase);
    expect_failure("mov esp,0", {0xBC, 0x00, 0x00, 0x00, 0x00, 0xC3}, kBase,
                   kBase, kCodeEsp, kBase);
    expect_failure("mov eax,ebp", {0x89, 0xE8, 0xC3}, kBase, kBase,
                   kCodeEsp, kBase);
    expect_failure("empty code", {}, kBase, kBase, kCodeDecode, kBase,
                   "no guest bytes");
    expect_failure("missing ret", {0xB8, 0x01, 0x00, 0x00, 0x00}, kBase, kBase,
                   kCodeForm, std::nullopt, "no ret");
    expect_failure("trailing bytes after ret",
                   {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3, 0x90}, kBase, kBase,
                   kCodeForm, kBase + 5, "trailing");
    expect_failure("code_base mismatch", {0xC3}, kBase + 0x1000, kBase,
                   kCodeLayout, std::nullopt, "code_base");
    {
        const Diagnostic diagnostic =
            expect_failure("function_ea zero", {0xC3}, 0, 0, kCodeLayout,
                           std::nullopt, "non-zero function EA");
        CHECK(diagnostic.form.has_value());
        if (diagnostic.form.has_value()) {
            CHECK(diagnostic.form.value() == "function_ea");
        }
    }

    // Boundary: a null out is rejected with a Diagnostic; a null diagnostic is
    // allowed and leaves a failed out untouched.
    {
        Diagnostic diagnostic;
        const std::vector<u8> code{0xC3};
        const bool ok = codegen::analyze_leaf_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase,
            nullptr, &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.code == kCodeForm);
        CHECK(diagnostic.phase == "analyze");
    }
    {
        AbiFacts out = sentinel_facts();
        const bool ok = codegen::analyze_leaf_facts(
            std::span<const u8>(), kBase, kBase, &out, nullptr);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
    }
    {
        AbiFacts out = sentinel_facts();
        const std::vector<u8> code{0xC3};
        const bool ok = codegen::analyze_leaf_facts(
            std::span<const u8>(code.data(), code.size()), kBase, kBase, &out,
            nullptr);
        CHECK(ok);
        CHECK(out.scope == AbiFactsScope::V1StraightLineLeaf);
        CHECK(out.exit_writes.mask() == 0);
    }

    std::printf("abi facts probe: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
