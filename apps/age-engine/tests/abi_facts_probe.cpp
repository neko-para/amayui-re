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
#include "codegen/decode.h"
#include "codegen/v3_cfg.h"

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
using age::engine::u32;
using age::engine::u8;
using codegen::AbiFacts;
using codegen::AbiFactsScope;
using codegen::MemoryRead;
using codegen::MemoryWrite;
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
const char* kCodeUndef = "gen.undef_value_use";

bool call_analyze(std::initializer_list<u8> bytes, guest_ea code_base,
                  guest_ea function_ea, AbiFacts* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_leaf_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

bool call_analyze_v2(std::initializer_list<u8> bytes, guest_ea code_base,
                     guest_ea function_ea, AbiFacts* out,
                     Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_simple_frame_facts(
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
    MemoryWrite memory_write;
    memory_write.ea = 0xFEDCBA98u;
    memory_write.base = abi::Reg::EBX;
    memory_write.disp = 0xFFFFFFFCu;
    memory_write.width_bits = 32;
    facts.memory_writes.push_back(memory_write);
    MemoryRead memory_read;
    memory_read.ea = 0x01234567u;
    memory_read.base = abi::Reg::EDX;
    memory_read.disp = 0x0000000Cu;
    memory_read.width_bits = 32;
    facts.memory_reads.push_back(memory_read);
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
           lhs.memory_writes == rhs.memory_writes &&
           lhs.memory_reads == rhs.memory_reads &&
           lhs.arg_address_taken == rhs.arg_address_taken &&
           lhs.saved_restored == rhs.saved_restored &&
           lhs.cfg_blocks == rhs.cfg_blocks &&
           lhs.branches == rhs.branches &&
           lhs.flags_read == rhs.flags_read &&
           lhs.flags_written == rhs.flags_written;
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

AbiFacts expect_v2_ok(const char* label,
                       std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok = call_analyze_v2(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 success, got code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2SimpleFrameLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.normal_returns.size() == 1);
    return out;
}

Diagnostic expect_v2_failure(const char* label,
                             std::initializer_list<u8> bytes,
                             const char* expected_code,
                             std::optional<guest_ea> expected_insn_ea,
                             const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok = call_analyze_v2(bytes, kBase, kBase, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected V2 failure code=%s, but "
                             "analysis succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value()
                         ? diagnostic.form->c_str()
                         : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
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

bool call_analyze_v2_memory(std::initializer_list<u8> bytes, guest_ea code_base,
                            guest_ea function_ea, AbiFacts* out,
                            Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_memory_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_memory_ok(const char* label,
                             std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok = call_analyze_v2_memory(bytes, kBase, kBase, &out,
                                           &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2MemoryLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.normal_returns.size() == 1);
    return out;
}

Diagnostic expect_v2_memory_failure(const char* label,
                                    std::initializer_list<u8> bytes,
                                    const char* expected_code,
                                    std::optional<guest_ea> expected_insn_ea,
                                    const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok = call_analyze_v2_memory(bytes, kBase, kBase, &out,
                                           &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory failure code=%s, but "
                     "analysis succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory code=%s, got code=%s "
                     "form=%s reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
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

void expect_v2_memory_classify_ok(const char* label,
                                  std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_memory(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory classify success, got "
                     "code=%s reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_memory_classify_fail(const char* label,
                                    std::initializer_list<u8> bytes,
                                    const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_memory(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    if (result.diagnostic->code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected classify code=%s, got code=%s "
                     "reason=%s\n",
                     label, expected_code, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_memory_classifier() {
    // Positive: the target's general memory reads and stack-argument reads.
    expect_v2_memory_classify_ok("V2 memory mov r32,[base]",
                                 {0x8B, 0x08});  // mov ecx,[eax]
    expect_v2_memory_classify_ok("V2 memory mov r32,[base+disp]",
                                 {0x8B, 0x48, 0x04});  // mov ecx,[eax+4]
    expect_v2_memory_classify_ok("V2 memory sub r32,[base]",
                                 {0x2B, 0x08});  // sub ecx,[eax]
    expect_v2_memory_classify_ok("V2 memory mov r32,[ebp+8]",
                                 {0x8B, 0x45, 0x08});
    expect_v2_memory_classify_ok("V2 memory movzx byte [base+disp]",
                                 {0x0F, 0xB6, 0x41, 0x04});
    expect_v2_memory_classify_ok("V2 memory movzx byte [base]",
                                 {0x0F, 0xB6, 0x01});
    // Negative: writes, div, indexed/narrow/segment forms, and calls.
    expect_v2_memory_classify_fail("V2 memory memory write",
                                   {0x89, 0x08}, kCodeForm);  // mov [eax],ecx
    expect_v2_memory_classify_fail("V2 memory memory write to arg",
                                   {0x89, 0x45, 0x08}, kCodeEsp);
    expect_v2_memory_classify_fail("V2 memory div", {0xF7, 0x75, 0x0C},
                                   kCodeForm);
    expect_v2_memory_classify_fail("V2 memory indexed read",
                                   {0x8B, 0x4C, 0x88, 0x04}, kCodeForm);
    expect_v2_memory_classify_fail("V2 memory narrow read",
                                   {0x8A, 0x08}, kCodeForm);  // mov cl,[eax]
    expect_v2_memory_classify_fail("V2 memory segment read",
                                   {0x64, 0x8B, 0x08}, kCodeForm);
    expect_v2_memory_classify_fail("V2 memory call", {0xE8, 0, 0, 0, 0},
                                   kCodeOpUnclassified);
    expect_v2_memory_classify_fail("V2 memory local read",
                                   {0x8B, 0x4D, 0xFC}, kCodeEsp);
    // Negative: movzx is byte-[base+disp] only; word and register sources are
    // outside the V2 memory closed table.
    expect_v2_memory_classify_fail("V2 memory movzx word read",
                                   {0x0F, 0xB7, 0x41, 0x04}, kCodeForm);
    expect_v2_memory_classify_fail("V2 memory movzx register source",
                                   {0x0F, 0xB6, 0xC1}, kCodeForm);
}

void test_v2_simple_frame_facts() {
    // Positive: the real target's instruction sequence (synthetic EA here).
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; add eax,0xFFFFFFA0;
    // xor edx,edx; div [ebp+0Ch]; pop ebp; ret
    {
        const AbiFacts facts = expect_v2_ok(
            "V2 two stack args + div",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xC0, 0xA0, 0x33,
             0xD2, 0xF7, 0x75, 0x0C, 0x5D, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 15);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            const StackArgRead& r0 = facts.stack_arg_reads[0];
            const StackArgRead& r1 = facts.stack_arg_reads[1];
            CHECK(r0.ebp_relative);
            CHECK(r0.ebp_disp == 8);
            CHECK(r0.width_bits == 32);
            CHECK(!r0.written_before_read);
            CHECK(!r0.byval_copy);
            CHECK(!r0.object_field);
            CHECK(r0.address == 0);
            CHECK(r1.ebp_relative);
            CHECK(r1.ebp_disp == 12);
            CHECK(r1.width_bits == 32);
            CHECK(!r1.written_before_read);
        }
    }

    // Negative: non-standard frame (sub esp allocation is outside V2).
    expect_v2_failure("V2 non-standard sub esp frame",
                      {0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x8B, 0x45, 0x08,
                       0x5D, 0xC3},
                      kCodeForm, kBase + 3);
    // Negative: leave epilogue.
    expect_v2_failure("V2 leave epilogue",
                      {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00,
                       0xC9, 0xC3},
                      kCodeForm, kBase + 8);
    // Negative: frame base without push ebp.
    expect_v2_failure("V2 missing push ebp", {0x89, 0xE5, 0xC3}, kCodeForm,
                      kBase, "push ebp");
    // Negative: memory write (local/arg write) is not in V2.
    expect_v2_failure("V2 memory write",
                      {0x55, 0x89, 0xE5, 0x89, 0x45, 0x08, 0x5D, 0xC3},
                      kCodeEsp, kBase + 3);
    // Negative: local read [ebp-4] is not a stack argument.
    expect_v2_failure("V2 local read",
                      {0x55, 0x89, 0xE5, 0x8B, 0x45, 0xFC, 0x5D, 0xC3},
                      kCodeEsp, kBase + 3);
    // Negative: other memory base [ebx].
    expect_v2_failure("V2 non-EBP memory read",
                      {0x55, 0x89, 0xE5, 0x8B, 0x03, 0x5D, 0xC3}, kCodeForm,
                      kBase + 3);
    // Negative: register write outside EAX/ECX/EDX.
    expect_v2_failure("V2 write EBX",
                      {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x89, 0xC3, 0x5D,
                       0xC3},
                      kCodeForm, kBase + 6);
    // Negative: div without EDX provably zero.
    expect_v2_failure("V2 div without xor edx,edx",
                      {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0xF7, 0x75, 0x0C,
                       0x5D, 0xC3},
                      kCodeForm, kBase + 6, "EDX");
    // Negative: div with a register divisor.
    expect_v2_failure("V2 div register divisor",
                      {0x55, 0x89, 0xE5, 0x31, 0xD2, 0xF7, 0xF0, 0x5D, 0xC3},
                      kCodeForm, kBase + 5);
    // Negative: byte movzx belongs only to the V2 memory scope.
    expect_v2_failure("V2 simple frame rejects movzx",
                      {0x55, 0x8B, 0xEC, 0x0F, 0xB6, 0x41, 0x04, 0x5D, 0xC3},
                      kCodeForm, kBase + 3);
    // Negative: div with an 8-bit divisor (F6 /6 [ebp+0Ch]).
    expect_v2_failure("V2 div 8-bit divisor",
                      {0x55, 0x89, 0xE5, 0x31, 0xD2, 0xF6, 0x75, 0x0C, 0x5D,
                       0xC3},
                      kCodeEsp, kBase + 5);
    // Negative: div with a non-EBP memory divisor.
    expect_v2_failure("V2 div non-EBP divisor",
                      {0x55, 0x89, 0xE5, 0x31, 0xD2, 0xF7, 0x33, 0x5D, 0xC3},
                      kCodeForm, kBase + 5);
    // Negative: branch inside the V2 simple frame.
    expect_v2_failure("V2 branch",
                      {0x55, 0x89, 0xE5, 0xEB, 0x00, 0x5D, 0xC3}, kCodeForm,
                      kBase + 3);
    // Negative: cmp/test are not in the V2 flags-free table.
    expect_v2_failure("V2 cmp", {0x55, 0x89, 0xE5, 0x83, 0xF8, 0x01, 0x5D,
                                 0xC3},
                      kCodeForm, kBase + 3);
    // Negative: ret before pop ebp (frame epilogue order).
    expect_v2_failure("V2 ret without pop ebp", {0x55, 0x89, 0xE5, 0xC3},
                      kCodeForm, kBase + 3);
    // Negative: trailing bytes after ret.
    expect_v2_failure("V2 trailing after ret",
                      {0x55, 0x89, 0xE5, 0x5D, 0xC3, 0x90}, kCodeForm,
                      kBase + 4, "trailing");
    // Negative: missing ret.
    expect_v2_failure("V2 missing ret", {0x55, 0x89, 0xE5, 0x5D}, kCodeForm,
                      std::nullopt, "no ret");
    // Negative: code_base mismatch.
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x89, 0xE5, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_simple_frame_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
}

void test_v2_memory_facts() {
    // Positive: the real target's 21-byte sequence (synthetic EA here).
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
    // mov edx,[ebp+0Ch]; mov eax,[edx]; mov ecx,[ecx]; sub ecx,[eax];
    // mov eax,ecx; pop ebp; ret
    {
        const AbiFacts facts = expect_v2_memory_ok(
            "V2 memory target: two stack args + general memory reads",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x8B, 0x55, 0x0C,
             0x8B, 0x02, 0x8B, 0x09, 0x2B, 0x08, 0x8B, 0xC1, 0x5D, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 20);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        // General [eax]/[ecx]/[edx] reads are NOT stack-argument reads; only
        // [ebp+8] and [ebp+0Ch] are recorded.
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            const StackArgRead& r0 = facts.stack_arg_reads[0];
            const StackArgRead& r1 = facts.stack_arg_reads[1];
            CHECK(r0.ebp_relative);
            CHECK(r0.ebp_disp == 8);
            CHECK(r0.width_bits == 32);
            CHECK(r0.address == 0);
            CHECK(!r0.written_before_read);
            CHECK(r1.ebp_relative);
            CHECK(r1.ebp_disp == 12);
            CHECK(r1.width_bits == 32);
            CHECK(r1.address == 0);
        }
    }

    // Positive: general base+disp read (disp != 0) and a memory-source
    // arithmetic form; the general read does not become a stack argument.
    {
        const AbiFacts facts = expect_v2_memory_ok(
            "V2 memory base+disp read",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x04, 0x5D,
             0xC3});  // mov eax,[ebp+8]; mov ecx,[eax+4]; pop ebp; ret
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.stack_arg_reads.size() == 1);
        if (facts.stack_arg_reads.size() == 1) {
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
        }
    }
    {
        const AbiFacts facts = expect_v2_memory_ok(
            "V2 memory sub r32,[base+disp]",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x2B,
             0x48, 0x04, 0x8B, 0xC1, 0x5D,
             0xC3});  // mov eax,[ebp+8]; mov ecx,[ebp+0Ch]; sub ecx,[eax+4];
                      // mov eax,ecx; pop ebp; ret
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.stack_arg_reads.size() == 2);
    }

    // Positive: the real getter target 0x4D7090 sequence (synthetic EA here):
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
    // movzx eax, byte ptr [ecx+4]; pop ebp; ret
    // One stack arg at [ebp+8], a 32-bit general read and an 8-bit movzx read;
    // neither general read is recorded as a stack argument.
    {
        const AbiFacts facts = expect_v2_memory_ok(
            "V2 memory getter target: one stack arg + rd32 + movzx byte",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x0F, 0xB6,
             0x41, 0x04, 0x5D, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 13);
        }
        CHECK(facts.stack_arg_reads.size() == 1);
        if (facts.stack_arg_reads.size() == 1) {
            const StackArgRead& r0 = facts.stack_arg_reads[0];
            CHECK(r0.ebp_relative);
            CHECK(r0.ebp_disp == 8);
            CHECK(r0.width_bits == 32);
            CHECK(r0.address == 0);
            CHECK(!r0.written_before_read);
        }
    }

    // Negative: memory writes are outside the V2 memory table.
    expect_v2_memory_failure("V2 memory general memory write",
                             {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08,
                              0x5D, 0xC3},
                             kCodeForm, kBase + 6, "memory writes");
    expect_v2_memory_failure("V2 memory arg memory write",
                             {0x55, 0x89, 0xE5, 0x89, 0x45, 0x08, 0x5D, 0xC3},
                             kCodeEsp, kBase + 3);
    // Negative: a branch.
    expect_v2_memory_failure("V2 memory branch",
                             {0x55, 0x89, 0xE5, 0xEB, 0x00, 0x5D, 0xC3},
                             kCodeForm, kBase + 3);
    // Negative: a call is not in the normalized op table.
    expect_v2_memory_failure(
        "V2 memory call",
        {0x55, 0x89, 0xE5, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 3);
    // Negative: div belongs to the V2 simple-frame scope, not the memory scope.
    expect_v2_memory_failure("V2 memory div",
                             {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x31, 0xD2,
                              0xF7, 0x75, 0x0C, 0x5D, 0xC3},
                             kCodeForm, kBase + 8, "div");
    // Negative: indexed, narrow and segment-prefixed reads are outside the
    // normalized [base+disp] shape.
    expect_v2_memory_failure(
        "V2 memory indexed read",
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4C, 0x88, 0x04, 0x5D,
         0xC3},
        kCodeForm, kBase + 6);
    expect_v2_memory_failure("V2 memory narrow read",
                             {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8A, 0x08,
                              0x5D, 0xC3},
                             kCodeForm, kBase + 6);
    expect_v2_memory_failure("V2 memory movzx word read",
                             {0x55, 0x8B, 0xEC, 0x0F, 0xB7, 0x41, 0x04, 0x5D,
                              0xC3},
                             kCodeForm, kBase + 3);
    expect_v2_memory_failure("V2 memory segment read",
                             {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x64, 0x8B,
                              0x08, 0x5D, 0xC3},
                             kCodeForm, kBase + 6);
    // Negative: a local [ebp-4] read is not a stack argument or a general
    // non-frame-base read.
    expect_v2_memory_failure("V2 memory local read",
                             {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0xFC, 0x5D, 0xC3},
                             kCodeEsp, kBase + 3);
    // Negative: code_base mismatch and no ret.
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x89, 0xE5, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_memory_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
    expect_v2_memory_failure("V2 memory missing ret",
                             {0x55, 0x89, 0xE5, 0x5D}, kCodeForm,
                             std::nullopt, "no ret");
}


// ---- Probe-only V2 flag scope helpers -------------------------------------

bool call_analyze_v2_flag(std::initializer_list<u8> bytes, guest_ea code_base,
                          guest_ea function_ea, AbiFacts* out,
                          Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_flag_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_flag_ok(const char* label,
                           std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok = call_analyze_v2_flag(bytes, kBase, kBase, &out,
                                         &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2FlagLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.normal_returns.size() == 1);
    return out;
}

Diagnostic expect_v2_flag_failure(const char* label,
                                  std::initializer_list<u8> bytes,
                                  const char* expected_code,
                                  std::optional<guest_ea> expected_insn_ea,
                                  const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok = call_analyze_v2_flag(bytes, kBase, kBase, &out,
                                         &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag failure code=%s, but analysis "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(out.flags_read == 0);
    CHECK(out.flags_written == 0);
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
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

void expect_v2_flag_classify_ok(const char* label,
                                std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_flag(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag classify success, got code=%s "
                     "reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_flag_classify_fail(const char* label,
                                  std::initializer_list<u8> bytes,
                                  const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_flag(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    if (result.diagnostic->code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag classify code=%s, got code=%s "
                     "reason=%s\n",
                     label, expected_code, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_flag_classifier() {
    // Positive: the real target's instructions and the closed read-only
    // memory/flag/LEA shapes.
    expect_v2_flag_classify_ok("V2 flag mov r32,[ebp+8]", {0x8B, 0x45, 0x08});
    expect_v2_flag_classify_ok("V2 flag mov r32,[base]", {0x8B, 0x08});
    expect_v2_flag_classify_ok("V2 flag cmp [base],r32", {0x39, 0x08});
    expect_v2_flag_classify_ok("V2 flag test [base],r32", {0x85, 0x08});
    expect_v2_flag_classify_ok("V2 flag sbb edx,edx", {0x1B, 0xD2});
    expect_v2_flag_classify_ok("V2 flag neg edx", {0xF7, 0xDA});
    expect_v2_flag_classify_ok("V2 flag lea [edx+edx-1]",
                               {0x8D, 0x44, 0x12, 0xFF});
    expect_v2_flag_classify_ok("V2 flag lea [eax+ecx*4]",
                               {0x8D, 0x04, 0x88});
    expect_v2_flag_classify_ok("V2 flag mov r32,imm32",
                               {0xB8, 0x78, 0x56, 0x34, 0x12});
    // Negative: writes and forms outside the closed straight-line flag table.
    expect_v2_flag_classify_fail("V2 flag memory write", {0x89, 0x08},
                                 kCodeForm);
    expect_v2_flag_classify_fail("V2 flag movzx", {0x0F, 0xB6, 0x00},
                                 kCodeForm);
    expect_v2_flag_classify_fail("V2 flag add", {0x01, 0xC8}, kCodeForm);
    expect_v2_flag_classify_fail("V2 flag div", {0xF7, 0xF1},
                                 kCodeForm);
    expect_v2_flag_classify_fail("V2 flag branch", {0xEB, 0x00}, kCodeForm);
    expect_v2_flag_classify_fail("V2 flag call",
                                 {0xE8, 0x00, 0x00, 0x00, 0x00},
                                 kCodeOpUnclassified);
    expect_v2_flag_classify_fail("V2 flag lea with EBP base",
                                 {0x8D, 0x45, 0x08}, kCodeEsp);
    expect_v2_flag_classify_fail("V2 flag sbb memory source",
                                 {0x1B, 0x00}, kCodeForm);
    expect_v2_flag_classify_fail("V2 flag neg memory", {0xF7, 0x18},
                                 kCodeForm);
}

void test_v2_flag_facts() {
    // Positive: the real target's 27-byte sequence (synthetic EA here).
    {
        const AbiFacts facts = expect_v2_flag_ok(
            "V2 flag target: cmp [mem],r32; sbb; neg; lea",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x8B, 0x55, 0x0C,
             0x8B, 0x02, 0x8B, 0x09, 0x39, 0x08, 0x1B, 0xD2, 0xF7, 0xDA, 0x8D,
             0x44, 0x12, 0xFF, 0x5D, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 26);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[0].address == 0);
            CHECK(!facts.stack_arg_reads[0].written_before_read);
            CHECK(facts.stack_arg_reads[1].ebp_relative);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 12);
            CHECK(facts.stack_arg_reads[1].width_bits == 32);
            CHECK(facts.stack_arg_reads[1].address == 0);
        }
        CHECK(facts.flags_read == codegen::kFlagCf);
        CHECK(facts.flags_written ==
              (codegen::kFlagCf | codegen::kFlagZf));
    }

    // Positive: test/sbb/neg/lea with both stack args; flags defined by test
    // and read by sbb. ZF is defined but never consumed in this scope.
    {
        const AbiFacts facts = expect_v2_flag_ok(
            "V2 flag test+sbb+neg+lea",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x85, 0xC1,
             0x19, 0xC0, 0xF7, 0xD8, 0x8D, 0x44, 0x00, 0xFF, 0x5D, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.stack_arg_reads.size() == 2);
        CHECK(facts.flags_read == codegen::kFlagCf);
        CHECK(facts.flags_written ==
              (codegen::kFlagCf | codegen::kFlagZf));
    }

    // Positive: cmp with an EBP slot destination is still a read-only memory
    // operand and records the stack argument.
    {
        const AbiFacts facts = expect_v2_flag_ok(
            "V2 flag cmp [ebp+8],eax",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x39, 0x45, 0x08, 0x19, 0xC0,
             0x5D, 0xC3});
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.stack_arg_reads.size() == 2);
        CHECK(facts.flags_read == codegen::kFlagCf);
    }

    // Negative: sbb consumes CF before any cmp/test/sbb/neg defines it.
    expect_v2_flag_failure(
        "V2 flag sbb without CF definition",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x19, 0xC0,
         0x5D, 0xC3},
        kCodeUndef, kBase + 9, "CF/ZF");
    // Negative: only [ebp+8] is read; the scope requires both slots.
    expect_v2_flag_failure(
        "V2 flag missing second stack arg",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xC8, 0x5D, 0xC3},
        kCodeForm, std::nullopt, "stack");
    // Negative: a third stack slot is outside the two-argument shape.
    expect_v2_flag_failure(
        "V2 flag third stack arg",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55,
         0x10, 0x5D, 0xC3},
        kCodeForm, std::nullopt, "stack");
    // Negative: memory write.
    expect_v2_flag_failure(
        "V2 flag memory write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x89, 0x08,
         0x5D, 0xC3},
        kCodeForm, kBase + 9, "memory writes");
    // Negative: branch and call.
    expect_v2_flag_failure(
        "V2 flag branch",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0xEB, 0x00,
         0x5D, 0xC3},
        kCodeForm, kBase + 9);
    expect_v2_flag_failure(
        "V2 flag call",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0xE8, 0x00,
         0x00, 0x00, 0x00, 0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 9);
    // Negative: LEA with a frame base is not arithmetic over non-frame GPRs.
    expect_v2_flag_failure(
        "V2 flag lea frame base",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8D, 0x45,
         0x08, 0x5D, 0xC3},
        kCodeEsp, kBase + 9);
    // Negative: add and movzx are not in the flag closed table.
    expect_v2_flag_failure(
        "V2 flag add",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x01, 0xC8,
         0x5D, 0xC3},
        kCodeForm, kBase + 9);
    expect_v2_flag_failure(
        "V2 flag movzx",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x0F, 0xB6,
         0x00, 0x5D, 0xC3},
        kCodeForm, kBase + 9);
    // Negative: sbb memory source and neg memory destination.
    expect_v2_flag_failure(
        "V2 flag sbb memory source",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x39, 0xC8,
         0x1B, 0x00, 0x5D, 0xC3},
        kCodeForm, kBase + 11);
    expect_v2_flag_failure(
        "V2 flag neg memory",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x39, 0xC8,
         0xF7, 0x18, 0x5D, 0xC3},
        kCodeForm, kBase + 11);
    // Negative: missing ret.
    expect_v2_flag_failure(
        "V2 flag missing ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x5D},
        kCodeForm, std::nullopt, "no ret");
    // Negative: code_base mismatch.
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x89, 0xE5, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_flag_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
}


// ---- Probe-only V2 I64 scope helpers --------------------------------------

bool call_analyze_v2_i64(std::initializer_list<u8> bytes, guest_ea code_base,
                         guest_ea function_ea, AbiFacts* out,
                         Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_i64_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_i64_ok(const char* label,
                          std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok = call_analyze_v2_i64(bytes, kBase, kBase, &out,
                                        &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2I64Leaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.normal_returns.size() == 1);
    CHECK(out.flags_read == 0);
    return out;
}

Diagnostic expect_v2_i64_failure(const char* label,
                                 std::initializer_list<u8> bytes,
                                 const char* expected_code,
                                 std::optional<guest_ea> expected_insn_ea,
                                 const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok = call_analyze_v2_i64(bytes, kBase, kBase, &out,
                                        &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 failure code=%s, but analysis "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    } else if (!diagnostic.insn_ea.has_value()) {
        // Expected no instruction EA: fine.
    }
    return diagnostic;
}

const std::initializer_list<u8> kV2I64TargetBytes = {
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

void expect_v2_i64_classify_ok(const char* label,
                               std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_i64(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 classify success, got code=%s "
                     "reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_i64_classify_fail(const char* label,
                                 std::initializer_list<u8> bytes,
                                 const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_i64(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_i64_classifier() {
    expect_v2_i64_classify_ok("V2 I64 push esi", {0x56});
    expect_v2_i64_classify_ok("V2 I64 push edi", {0x57});
    expect_v2_i64_classify_ok("V2 I64 pop edi", {0x5F});
    expect_v2_i64_classify_ok("V2 I64 pop esi", {0x5E});
    expect_v2_i64_classify_ok("V2 I64 cdq", {0x99});
    expect_v2_i64_classify_ok("V2 I64 shld edx,eax,8",
                              {0x0F, 0xA4, 0xC2, 0x08});
    expect_v2_i64_classify_ok("V2 I64 shl eax,8", {0xC1, 0xE0, 0x08});
    expect_v2_i64_classify_ok("V2 I64 or esi,eax", {0x0B, 0xF0});
    expect_v2_i64_classify_ok("V2 I64 mov esi,eax", {0x8B, 0xF0});
    expect_v2_i64_classify_ok("V2 I64 movzx eax,byte [ecx+0Dh]",
                              {0x0F, 0xB6, 0x41, 0x0D});
    expect_v2_i64_classify_ok("V2 I64 mov ecx,[eax]", {0x8B, 0x08});
    expect_v2_i64_classify_ok("V2 I64 mov eax,[ebp+8]",
                              {0x8B, 0x45, 0x08});

    expect_v2_i64_classify_fail("V2 I64 memory write", {0x89, 0x08},
                                kCodeForm);
    expect_v2_i64_classify_fail("V2 I64 branch", {0xEB, 0x00}, kCodeForm);
    expect_v2_i64_classify_fail("V2 I64 call",
                                {0xE8, 0x00, 0x00, 0x00, 0x00},
                                kCodeOpUnclassified);
    expect_v2_i64_classify_fail("V2 I64 write ebx", {0x8B, 0xD8},
                                kCodeForm);
    expect_v2_i64_classify_fail("V2 I64 shl by cl", {0xD3, 0xE0},
                                kCodeForm);
    expect_v2_i64_classify_fail("V2 I64 push ebx", {0x53}, kCodeForm);
    expect_v2_i64_classify_fail("V2 I64 add", {0x01, 0xC8}, kCodeForm);
    expect_v2_i64_classify_fail("V2 I64 local read", {0x8B, 0x45, 0xFC},
                                kCodeEsp);
}

void expect_old_scope_rejects(const char* label,
                              std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::DecodedInsn& insn = decoded.insn.value();
    const codegen::ClassifyResult v1 = codegen::classify_v1(insn, {}, kBase);
    const codegen::ClassifyResult simple =
        codegen::classify_v2_simple_frame(insn, {}, kBase);
    const codegen::ClassifyResult memory =
        codegen::classify_v2_memory(insn, {}, kBase);
    const codegen::ClassifyResult flag =
        codegen::classify_v2_flag(insn, {}, kBase);
    const codegen::ClassifyResult v3 = codegen::classify_v3_cfg(insn, {}, kBase);
    for (const codegen::ClassifyResult* result :
         {&v1, &simple, &memory, &flag, &v3}) {
        if (result->ok() || !result->diagnostic.has_value()) {
            std::fprintf(stderr, "FAIL %s: old scope accepted the V2 I64 "
                                 "instruction\n",
                         label);
            ++g_failures;
            continue;
        }
        CHECK(result->diagnostic->code == kCodeOpUnclassified);
    }
}

void test_v2_i64_facts() {
    // Positive: the real 135-byte target. One [ebp+8] arg, ESI/EDI saved and
    // restored (not clobbers), EDX defined as the high half, flags written by
    // shl/shld/or but never read.
    {
        const AbiFacts facts = expect_v2_i64_ok("V2 I64 real target",
                                                kV2I64TargetBytes);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 0x86u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.stack_arg_reads.size() == 1);
        if (facts.stack_arg_reads.size() == 1) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[0].address == 0);
            CHECK(!facts.stack_arg_reads[0].written_before_read);
        }
        CHECK(facts.saved_restored.size() == 2);
        if (facts.saved_restored.size() == 2) {
            CHECK(facts.saved_restored[0].reg == abi::Reg::ESI);
            CHECK(facts.saved_restored[0].save_ea == kBase + 0x11u);
            CHECK(facts.saved_restored[0].restore_eas.size() == 1);
            if (facts.saved_restored[0].restore_eas.size() == 1) {
                CHECK(facts.saved_restored[0].restore_eas[0] ==
                      kBase + 0x84u);
            }
            CHECK(facts.saved_restored[1].reg == abi::Reg::EDI);
            CHECK(facts.saved_restored[1].save_ea == kBase + 0x1Bu);
            CHECK(facts.saved_restored[1].restore_eas.size() == 1);
            if (facts.saved_restored[1].restore_eas.size() == 1) {
                CHECK(facts.saved_restored[1].restore_eas[0] ==
                      kBase + 0x83u);
            }
        }
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == codegen::kLogicFlags);
    }

    // Positive: an unsaved ESI write is reported honestly as an exit write
    // (the analyzer does not silently treat it as saved/restored).
    {
        const AbiFacts facts = expect_v2_i64_ok(
            "V2 I64 unsaved ESI write",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x99, 0x8B, 0xF0, 0x5D,
             0xC3});
        CHECK(facts.saved_restored.empty());
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::EDX)
                   .with(abi::Reg::ESI)));
    }

    // Positive: a read before write is recorded in entry_live_in (the ABI
    // inference/codegen then reject it; facts itself does not guess inputs).
    {
        const AbiFacts facts = expect_v2_i64_ok(
            "V2 I64 entry live-in EAX",
            {0x55, 0x8B, 0xEC, 0x8B, 0xC8, 0x8B, 0x45, 0x08, 0x99, 0x5D,
             0xC3});
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EAX));
    }

    // Negative: the I64 return requires both EAX and EDX at ret.
    expect_v2_i64_failure(
        "V2 I64 ret lacks EDX",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3}, kCodeUndef,
        kBase + 7, "EDX");
    // Negative: two stack-argument reads (the closed shape is exactly one).
    expect_v2_i64_failure(
        "V2 I64 two stack args",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0xBA, 0x00,
         0x00, 0x00, 0x00, 0x5D, 0xC3},
        kCodeForm, std::nullopt, "exactly one");
    // Negative: unsupported memory write / branch / call / EBX write / shl by
    // CL.
    expect_v2_i64_failure(
        "V2 I64 memory write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08, 0xBA, 0x00, 0x00,
         0x00, 0x00, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "memory writes");
    expect_v2_i64_failure(
        "V2 I64 branch",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0xBA, 0x00, 0x00,
         0x00, 0x00, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "branches");
    expect_v2_i64_failure(
        "V2 I64 call",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xE8, 0x00, 0x00, 0x00, 0x00,
         0xBA, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 6);
    expect_v2_i64_failure(
        "V2 I64 write EBX",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xD8, 0x99, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_i64_failure(
        "V2 I64 shl by CL",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xD3, 0xE0, 0x99, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    // Negative: callee-saved restore without a save, save after write, and
    // save/restore cross-order.
    expect_v2_i64_failure(
        "V2 I64 pop ESI without save",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xBA, 0x00, 0x00, 0x00, 0x00,
         0x5E, 0x5D, 0xC3},
        kCodeForm, kBase + 11, "LIFO");
    expect_v2_i64_failure(
        "V2 I64 save after write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xF0, 0x56, 0x99, 0x5E,
         0x5D, 0xC3},
        kCodeForm, kBase + 8, "saved after");
    // Negative: missing ret and code_base mismatch.
    expect_v2_i64_failure(
        "V2 I64 missing ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x99, 0x5D}, kCodeForm,
        std::nullopt, "no ret");
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_i64_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }

    // Old scopes keep rejecting the new IR ops (only V2 I64 owns them).
    expect_old_scope_rejects("old scopes reject cdq", {0x99});
    expect_old_scope_rejects("old scopes reject shl", {0xC1, 0xE0, 0x08});
    expect_old_scope_rejects("old scopes reject shld",
                             {0x0F, 0xA4, 0xC2, 0x08});
}


// ---- Probe-only V2 memory+shift scope helpers ------------------------------

bool call_analyze_v2_shift(std::initializer_list<u8> bytes, guest_ea code_base,
                           guest_ea function_ea, AbiFacts* out,
                           Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_shift_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_shift_ok(const char* label,
                            std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok = call_analyze_v2_shift(bytes, kBase, kBase, &out,
                                          &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2ShiftLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.normal_returns.size() == 1);
    CHECK(out.flags_read == 0);
    return out;
}

Diagnostic expect_v2_shift_failure(const char* label,
                                   std::initializer_list<u8> bytes,
                                   const char* expected_code,
                                   std::optional<guest_ea> expected_insn_ea,
                                   const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok = call_analyze_v2_shift(bytes, kBase, kBase, &out,
                                          &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift failure code=%s, but analysis "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

const std::initializer_list<u8> kV2ShiftTargetBytes = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
    0x0F, 0xB6, 0x41, 0x11, 0x0F, 0xB6, 0x51, 0x10,
    0xC1, 0xE0, 0x08, 0x0B, 0xC2, 0x0F, 0xB6, 0x51,
    0x0F, 0x0F, 0xB6, 0x49, 0x0E, 0xC1, 0xE0, 0x08,
    0x0B, 0xC2, 0xC1, 0xE0, 0x08, 0x0B, 0xC1, 0x5D,
    0xC3,
};

void expect_v2_shift_classify_ok(const char* label,
                                 std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_shift(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift classify success, got code=%s "
                     "reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_shift_classify_fail(const char* label,
                                   std::initializer_list<u8> bytes,
                                   const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_shift(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_shift_classifier() {
    expect_v2_shift_classify_ok("V2 shift push ebp", {0x55});
    expect_v2_shift_classify_ok("V2 shift pop ebp", {0x5D});
    expect_v2_shift_classify_ok("V2 shift mov ebp,esp", {0x8B, 0xEC});
    expect_v2_shift_classify_ok("V2 shift shl eax,8", {0xC1, 0xE0, 0x08});
    expect_v2_shift_classify_ok("V2 shift or eax,edx", {0x0B, 0xC2});
    expect_v2_shift_classify_ok("V2 shift or eax,imm8", {0x83, 0xC8, 0x08});
    expect_v2_shift_classify_ok("V2 shift movzx eax,byte [ecx+11h]",
                                {0x0F, 0xB6, 0x41, 0x11});
    expect_v2_shift_classify_ok("V2 shift mov ecx,[eax]", {0x8B, 0x08});
    expect_v2_shift_classify_ok("V2 shift mov eax,[ebp+8]",
                                {0x8B, 0x45, 0x08});

    expect_v2_shift_classify_fail("V2 shift memory write", {0x89, 0x08},
                                  kCodeForm);
    expect_v2_shift_classify_fail("V2 shift branch", {0xEB, 0x00},
                                  kCodeForm);
    expect_v2_shift_classify_fail("V2 shift call",
                                  {0xE8, 0x00, 0x00, 0x00, 0x00},
                                  kCodeOpUnclassified);
    expect_v2_shift_classify_fail("V2 shift unknown op imul",
                                  {0x0F, 0xAF, 0xC1}, kCodeOpUnclassified);
    expect_v2_shift_classify_fail("V2 shift div", {0xF7, 0xF1}, kCodeForm);
    expect_v2_shift_classify_fail("V2 shift shl by cl", {0xD3, 0xE0},
                                  kCodeForm);
    expect_v2_shift_classify_fail("V2 shift push esi", {0x56}, kCodeForm);
    expect_v2_shift_classify_fail("V2 shift write ebx", {0x8B, 0xD8},
                                  kCodeForm);
    expect_v2_shift_classify_fail("V2 shift add", {0x01, 0xC8}, kCodeForm);
    expect_v2_shift_classify_fail("V2 shift cmp", {0x39, 0xC1}, kCodeForm);
    expect_v2_shift_classify_fail("V2 shift local read", {0x8B, 0x45, 0xFC},
                                  kCodeEsp);
}

void test_v2_shift_facts() {
    // Positive: the real 41-byte target. One [ebp+8] arg, EAX/ECX/EDX
    // written, no other writes, flags written by shl/or but never read.
    {
        const AbiFacts facts =
            expect_v2_shift_ok("V2 shift real target", kV2ShiftTargetBytes);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 0x28u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.stack_arg_reads.size() == 1);
        if (facts.stack_arg_reads.size() == 1) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[0].address == 0);
            CHECK(!facts.stack_arg_reads[0].written_before_read);
        }
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == codegen::kLogicFlags);
    }

    // Positive: a read before write is recorded in entry_live_in (the ABI
    // inference/codegen then reject it; facts itself does not guess inputs).
    {
        const AbiFacts facts = expect_v2_shift_ok(
            "V2 shift entry live-in ECX",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xC1, 0x5D, 0xC3});
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
    }

    // Positive: shl with a masked count of zero writes no flags (no-op
    // destination write) while the instruction is still accepted.
    {
        const AbiFacts facts = expect_v2_shift_ok(
            "V2 shift shl by 0x20 masks to zero",
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC1, 0xE0, 0x20, 0x5D,
             0xC3});
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == 0);
    }

    // Negative: the I32 return requires EAX at ret.
    expect_v2_shift_failure(
        "V2 shift ret lacks EAX",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x5D, 0xC3}, kCodeUndef,
        kBase + 7, "EAX");
    // Negative: two stack-argument reads (the closed shape is exactly one).
    expect_v2_shift_failure(
        "V2 shift two stack args",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x5D,
         0xC3},
        kCodeForm, std::nullopt, "exactly one");
    // Negative: unsupported memory write / branch / call / div / EBX write /
    // shl by CL / cmp / unknown op.
    expect_v2_shift_failure(
        "V2 shift memory write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "memory writes");
    expect_v2_shift_failure(
        "V2 shift branch",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "branches");
    expect_v2_shift_failure(
        "V2 shift call",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xE8, 0x00, 0x00, 0x00, 0x00,
         0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 6);
    expect_v2_shift_failure(
        "V2 shift unknown op",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x0F, 0xAF, 0xC1, 0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 6);
    expect_v2_shift_failure(
        "V2 shift div",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xF7, 0xF1, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_shift_failure(
        "V2 shift write EBX",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xD8, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_shift_failure(
        "V2 shift shl by CL",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xD3, 0xE0, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_shift_failure(
        "V2 shift cmp (flags consumed)",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x39, 0xC1, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    // Negative: missing ret and code_base mismatch.
    expect_v2_shift_failure(
        "V2 shift missing ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D}, kCodeForm, std::nullopt,
        "no ret");
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_shift_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }

    // Old scopes keep rejecting the shift/new IR op (V2 shift owns the
    // memory+shift shape; old scopes are unchanged).
    expect_old_scope_rejects("old scopes reject shift shl", {0xC1, 0xE0, 0x08});
}


// ---- Probe-only V2 FP scope helpers ----------------------------------------

bool call_analyze_v2_fp(std::initializer_list<u8> bytes, guest_ea code_base,
                        guest_ea function_ea, AbiFacts* out,
                        Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_fp_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_fp_ok(const char* label,
                         std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_analyze_v2_fp(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2FpLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.normal_returns.size() == 1);
    CHECK(out.flags_read == 0);
    return out;
}

Diagnostic expect_v2_fp_failure(const char* label,
                                std::initializer_list<u8> bytes,
                                const char* expected_code,
                                std::optional<guest_ea> expected_insn_ea,
                                const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok =
        call_analyze_v2_fp(bytes, kBase, kBase, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP failure code=%s, but analysis "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void expect_v2_fp_classify_ok(const char* label,
                              std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_fp(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP classify success, got code=%s "
                     "reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_fp_classify_fail(const char* label,
                                std::initializer_list<u8> bytes,
                                const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_fp(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_fp_classifier() {
    expect_v2_fp_classify_ok("V2 FP push ebp", {0x55});
    expect_v2_fp_classify_ok("V2 FP pop ebp", {0x5D});
    expect_v2_fp_classify_ok("V2 FP mov ebp,esp", {0x8B, 0xEC});
    expect_v2_fp_classify_ok("V2 FP mov eax,[ebp+8]",
                             {0x8B, 0x45, 0x08});
    expect_v2_fp_classify_ok("V2 FP arg slot write", {0x89, 0x45, 0x08});
    expect_v2_fp_classify_ok("V2 FP mov eax,imm32",
                             {0xB8, 0x00, 0x00, 0x80, 0xBF});
    expect_v2_fp_classify_ok("V2 FP mov eax,ecx", {0x8B, 0xC1});
    expect_v2_fp_classify_ok("V2 FP and eax,imm32",
                             {0x25, 0x00, 0x00, 0x80, 0xBF});
    expect_v2_fp_classify_ok("V2 FP and eax,ecx", {0x21, 0xC8});
    expect_v2_fp_classify_ok("V2 FP and eax,imm8", {0x83, 0xE0, 0x7F});
    expect_v2_fp_classify_ok("V2 FP or eax,imm32",
                             {0x0D, 0x00, 0x00, 0x80, 0x3F});
    expect_v2_fp_classify_ok("V2 FP or eax,edx", {0x09, 0xD0});
    expect_v2_fp_classify_ok("V2 FP or eax,imm8", {0x83, 0xC8, 0x08});
    expect_v2_fp_classify_ok("V2 FP fld dword [ebp+8]",
                             {0xD9, 0x45, 0x08});
    expect_v2_fp_classify_ok("V2 FP fld dword [ebp+0Ch]",
                             {0xD9, 0x45, 0x0C});
    expect_v2_fp_classify_ok("V2 FP nop", {0x90});
    expect_v2_fp_classify_ok("V2 FP ret", {0xC3});

    expect_v2_fp_classify_fail("V2 FP general memory write", {0x89, 0x08},
                               kCodeForm);
    expect_v2_fp_classify_fail("V2 FP local write", {0x89, 0x45, 0xFC},
                               kCodeEsp);
    expect_v2_fp_classify_fail("V2 FP general memory read", {0x8B, 0x00},
                               kCodeForm);
    expect_v2_fp_classify_fail("V2 FP write EBX", {0x8B, 0xD8}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP and memory source", {0x23, 0x00},
                               kCodeForm);
    expect_v2_fp_classify_fail("V2 FP add", {0x01, 0xC8}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP cmp", {0x39, 0xC8}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP branch", {0xEB, 0x00}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP call",
                               {0xE8, 0x00, 0x00, 0x00, 0x00},
                               kCodeOpUnclassified);
    expect_v2_fp_classify_fail("V2 FP fld local", {0xD9, 0x45, 0xFC},
                               kCodeEsp);
    expect_v2_fp_classify_fail("V2 FP fld general memory", {0xD9, 0x00},
                               kCodeForm);
    expect_v2_fp_classify_fail("V2 FP fld qword", {0xDD, 0x00}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP fld st(1)", {0xD9, 0xC1}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP fldcw", {0xD9, 0x28},
                               kCodeOpUnclassified);
    expect_v2_fp_classify_fail("V2 FP x87 fadd", {0xD8, 0x00},
                               kCodeOpUnclassified);
    expect_v2_fp_classify_fail("V2 FP x87 fstp", {0xD9, 0x18},
                               kCodeOpUnclassified);
    expect_v2_fp_classify_fail("V2 FP lea", {0x8D, 0x45, 0x08}, kCodeEsp);
    expect_v2_fp_classify_fail("V2 FP push esi", {0x56}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP div", {0xF7, 0xF1}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP shl", {0xD1, 0xE0}, kCodeForm);
    expect_v2_fp_classify_fail("V2 FP movzx", {0x0F, 0xB6, 0x00},
                               kCodeForm);
    expect_v2_fp_classify_fail("V2 FP xchg", {0x91},
                               kCodeOpUnclassified);
    expect_v2_fp_classify_fail("V2 FP local read", {0x8B, 0x45, 0xFC},
                               kCodeEsp);
}

void test_v2_fp_facts() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x25, 0x00,
        0x00, 0x80, 0xBF, 0x0D, 0x00, 0x00, 0x80, 0x3F,
        0x89, 0x45, 0x08, 0xD9, 0x45, 0x08, 0x5D, 0xC3,
    };

    // Positive: the real 24-byte target. Real exit writes are EAX (the mov/
    // and/or path) and ST0 (the fld); the arg-slot write is not guest memory.
    {
        const AbiFacts facts = expect_v2_fp_ok("V2 FP real target", target);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ST0)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 0x17u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        // One read-before-write [ebp+8] parameter read and the fld read after
        // the arg-slot write (written_before_read=true).
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[0].address == 0);
            CHECK(!facts.stack_arg_reads[0].written_before_read);
            CHECK(facts.stack_arg_reads[1].ebp_relative);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[1].width_bits == 32);
            CHECK(facts.stack_arg_reads[1].address == 0);
            CHECK(facts.stack_arg_reads[1].written_before_read);
        }
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == codegen::kLogicFlags);
    }

    // Positive: fld dword directly from the [ebp+8] slot needs no EAX write;
    // the exit write is ST0 only.
    {
        const AbiFacts facts = expect_v2_fp_ok(
            "V2 FP direct fld", {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0x5D,
                                 0xC3});
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::ST0));
        CHECK(facts.stack_arg_reads.size() == 1);
        if (facts.stack_arg_reads.size() == 1) {
            CHECK(!facts.stack_arg_reads[0].written_before_read);
        }
        CHECK(facts.flags_written == 0);
    }

    // Negative: ret requires the ST0 return definition (one fld).
    expect_v2_fp_failure(
        "V2 FP ret without fld",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x25, 0x00, 0x00, 0x80, 0xBF,
         0x5D, 0xC3},
        kCodeUndef, kBase + 12, "ST0");
    // Negative: two flds would require x87 stack topology, which is not
    // modeled.
    expect_v2_fp_failure(
        "V2 FP two flds",
        {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0xD9, 0x45, 0x08, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "exactly one fld");
    // Negative: non-dword fld / st(i) / fenv / x87 arithmetic / FPU stack.
    expect_v2_fp_failure("V2 FP fld qword",
                         {0x55, 0x8B, 0xEC, 0xDD, 0x00, 0x5D, 0xC3}, kCodeForm,
                         kBase + 3);
    expect_v2_fp_failure("V2 FP fld st(1)",
                         {0x55, 0x8B, 0xEC, 0xD9, 0xC1, 0x5D, 0xC3}, kCodeForm,
                         kBase + 3);
    expect_v2_fp_failure("V2 FP fldcw",
                         {0x55, 0x8B, 0xEC, 0xD9, 0x28, 0x5D, 0xC3},
                         kCodeOpUnclassified, kBase + 3);
    expect_v2_fp_failure("V2 FP fadd",
                         {0x55, 0x8B, 0xEC, 0xD8, 0x00, 0x5D, 0xC3},
                         kCodeOpUnclassified, kBase + 3);
    // Negative: memory writes are only the [ebp+8] arg slot; general memory
    // writes/reads and other arg slots are rejected.
    expect_v2_fp_failure(
        "V2 FP general memory write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "memory writes");
    expect_v2_fp_failure(
        "V2 FP arg slot 1 write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x45, 0x0C, 0xD9, 0x45,
         0x08, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "only accepts the arg-slot write");
    expect_v2_fp_failure(
        "V2 FP fld other arg slot",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xD9, 0x45, 0x0C, 0x5D, 0xC3},
        kCodeForm, std::nullopt, "plain 32-bit [ebp+8]");
    expect_v2_fp_failure(
        "V2 FP general memory read",
        {0x55, 0x8B, 0xEC, 0x8B, 0x00, 0x5D, 0xC3}, kCodeForm, kBase + 3);
    // Negative: locals, branches, calls, flags consumers and missing ret.
    expect_v2_fp_failure(
        "V2 FP local read",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0xFC, 0x5D, 0xC3}, kCodeEsp,
        kBase + 3);
    expect_v2_fp_failure("V2 FP branch",
                         {0x55, 0x8B, 0xEC, 0xEB, 0x00, 0x5D, 0xC3}, kCodeForm,
                         kBase + 3, "branches");
    expect_v2_fp_failure(
        "V2 FP call",
        {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 3);
    expect_v2_fp_failure(
        "V2 FP cmp", {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x39, 0xC8, 0x5D,
                      0xC3},
        kCodeForm, kBase + 6);
    expect_v2_fp_failure("V2 FP missing ret",
                         {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D}, kCodeForm,
                         std::nullopt, "no ret");
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_fp_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }

    // Old scopes keep rejecting the new fld IR op; V2 FP owns it.
    expect_old_scope_rejects("old scopes reject fld", {0xD9, 0x00});
}


// ---- Probe-only V2 write/zeroing scope helpers -----------------------------

bool call_analyze_v2_write(std::initializer_list<u8> bytes, guest_ea code_base,
                           guest_ea function_ea, AbiFacts* out,
                           Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_write_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_write_ok(const char* label,
                            std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_analyze_v2_write(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2WriteLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.normal_returns.size() == 1);
    CHECK(out.flags_read == 0);
    return out;
}

Diagnostic expect_v2_write_failure(const char* label,
                                   std::initializer_list<u8> bytes,
                                   const char* expected_code,
                                   std::optional<guest_ea> expected_insn_ea,
                                   const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok =
        call_analyze_v2_write(bytes, kBase, kBase, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write failure code=%s, but analysis "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void expect_v2_write_classify_ok(const char* label,
                                 std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_write(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write classify success, got code=%s "
                     "reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_write_classify_fail(const char* label,
                                   std::initializer_list<u8> bytes,
                                   const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_write(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_write_classifier() {
    expect_v2_write_classify_ok("V2 write push ebp", {0x55});
    expect_v2_write_classify_ok("V2 write pop ebp", {0x5D});
    expect_v2_write_classify_ok("V2 write mov ebp,esp", {0x8B, 0xEC});
    expect_v2_write_classify_ok("V2 write mov ecx,[ebp+8]",
                                {0x8B, 0x4D, 0x08});
    expect_v2_write_classify_ok("V2 write mov eax,ecx", {0x8B, 0xC1});
    expect_v2_write_classify_ok("V2 write mov eax,imm32",
                                {0xB8, 0x05, 0x00, 0x00, 0x00});
    expect_v2_write_classify_ok("V2 write xor eax,eax", {0x33, 0xC0});
    expect_v2_write_classify_ok("V2 write xor ecx,ecx", {0x33, 0xC9});
    expect_v2_write_classify_ok("V2 write xor edx,edx", {0x33, 0xD2});
    expect_v2_write_classify_ok("V2 write mov [ecx],eax", {0x89, 0x01});
    expect_v2_write_classify_ok("V2 write mov [ecx+4],eax",
                                {0x89, 0x41, 0x04});
    expect_v2_write_classify_ok("V2 write mov [ecx+0Ch],eax",
                                {0x89, 0x41, 0x0C});
    expect_v2_write_classify_ok("V2 write mov [eax+4],ecx",
                                {0x89, 0x48, 0x04});
    expect_v2_write_classify_ok("V2 write negative disp",
                                {0x89, 0x41, 0xFC});
    expect_v2_write_classify_ok("V2 write nop", {0x90});
    expect_v2_write_classify_ok("V2 write ret", {0xC3});
    expect_v2_write_classify_ok("V2 write ret imm16", {0xC2, 0x04, 0x00});

    expect_v2_write_classify_fail("V2 write general memory read",
                                  {0x8B, 0x01}, kCodeForm);
    expect_v2_write_classify_fail("V2 write movzx byte read",
                                  {0x0F, 0xB6, 0x01}, kCodeForm);
    expect_v2_write_classify_fail("V2 write branch", {0xEB, 0x00},
                                  kCodeForm);
    expect_v2_write_classify_fail("V2 write call",
                                  {0xE8, 0x00, 0x00, 0x00, 0x00},
                                  kCodeOpUnclassified);
    expect_v2_write_classify_fail("V2 write unknown op imul",
                                  {0x0F, 0xAF, 0xC1}, kCodeOpUnclassified);
    expect_v2_write_classify_fail("V2 write xchg", {0x91},
                                  kCodeOpUnclassified);
    expect_v2_write_classify_fail("V2 write div", {0xF7, 0xF1}, kCodeForm);
    expect_v2_write_classify_fail("V2 write add", {0x01, 0xC8}, kCodeForm);
    expect_v2_write_classify_fail("V2 write cmp", {0x39, 0xC8}, kCodeForm);
    expect_v2_write_classify_fail("V2 write xor eax,ecx", {0x33, 0xC1},
                                  kCodeForm);
    expect_v2_write_classify_fail("V2 write write ebx", {0x8B, 0xD8},
                                  kCodeForm);
    expect_v2_write_classify_fail("V2 write push esi", {0x56}, kCodeForm);
    expect_v2_write_classify_fail("V2 write movzx", {0x0F, 0xB6, 0xC1},
                                  kCodeForm);
    expect_v2_write_classify_fail("V2 write indexed store",
                                  {0x89, 0x04, 0x11}, kCodeForm);
    expect_v2_write_classify_fail("V2 write arg slot store",
                                  {0x89, 0x45, 0x08}, kCodeEsp);
    expect_v2_write_classify_fail("V2 write local read",
                                  {0x8B, 0x45, 0xFC}, kCodeEsp);
    expect_v2_write_classify_fail("V2 write fld", {0xD9, 0x00},
                                  kCodeOpUnclassified);
    expect_v2_write_classify_fail("V2 write x87 fadd",
                                  {0xD8, 0x00}, kCodeOpUnclassified);
    expect_v2_write_classify_fail("V2 write operand-size prefix",
                                  {0x66, 0x89, 0x01}, kCodeForm);
}

void test_v2_write_facts() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0,
        0x89, 0x01, 0x89, 0x41, 0x04, 0x89, 0x41, 0x08,
        0x89, 0x41, 0x0C, 0x5D, 0xC3,
    };

    // Positive: the real 21-byte target: one [ebp+8] arg, EAX+ECX written,
    // four 32-bit stores at ECX+0/4/8/12, xor zeroing, plain ret.
    {
        const AbiFacts facts = expect_v2_write_ok("V2 write real target", target);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 0x14u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.stack_arg_reads.size() == 1);
        if (facts.stack_arg_reads.size() == 1) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[0].address == 0);
            CHECK(!facts.stack_arg_reads[0].written_before_read);
        }
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == codegen::kLogicFlags);
        CHECK(facts.memory_writes.size() == 4);
        if (facts.memory_writes.size() == 4) {
            const u32 disps[4] = {0u, 4u, 8u, 12u};
            const guest_ea eas[4] = {kBase + 8u, kBase + 10u, kBase + 13u,
                                     kBase + 16u};
            for (std::size_t i = 0; i < 4; ++i) {
                CHECK(facts.memory_writes[i].ea == eas[i]);
                CHECK(facts.memory_writes[i].base == abi::Reg::ECX);
                CHECK(facts.memory_writes[i].disp == disps[i]);
                CHECK(facts.memory_writes[i].width_bits == 32);
            }
        }
    }

    // Positive: mov r32,imm / mov r32,r32 and a store through an EAX base;
    // negative displacement wraps to a u32 displacement.
    {
        const AbiFacts facts = expect_v2_write_ok(
            "V2 write EAX base and imm/reg moves",
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xB8, 0x05, 0x00, 0x00,
             0x00, 0x8B, 0xD0, 0x89, 0x51, 0x08, 0x33, 0xD2, 0x89, 0x51,
             0xFC, 0x5D, 0xC3});
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.memory_writes.size() == 2);
        if (facts.memory_writes.size() == 2) {
            CHECK(facts.memory_writes[0].base == abi::Reg::ECX);
            CHECK(facts.memory_writes[0].disp == 8u);
            CHECK(facts.memory_writes[1].base == abi::Reg::ECX);
            CHECK(facts.memory_writes[1].disp == 0xFFFFFFFCu);
        }
        CHECK(facts.stack_arg_reads.size() == 1);
    }

    // Positive: ret imm16 is recorded as normal-return metadata; ABI
    // inference rejects it (not this facts scope).
    {
        const AbiFacts facts = expect_v2_write_ok(
            "V2 write ret imm16",
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x01,
             0x5D, 0xC2, 0x04, 0x00});
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ret_imm_bytes == 4);
        }
    }

    // Positive: a read-before-write base is recorded in entry_live_in (the
    // ABI inference/codegen then reject it; facts itself does not guess).
    {
        const AbiFacts facts = expect_v2_write_ok(
            "V2 write entry live-in EAX",
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x89, 0x01, 0x33, 0xC0,
             0x5D, 0xC3});
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::EAX));
    }

    // Negative: ret requires EAX (I32 return) to be defined.
    expect_v2_write_failure(
        "V2 write ret lacks EAX",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x89, 0x01, 0x5D, 0xC3},
        kCodeUndef, kBase + 9, "EAX");
    // Negative: the closed shape is exactly one [ebp+8] stack-argument read.
    expect_v2_write_failure(
        "V2 write no stack arg",
        {0x55, 0x8B, 0xEC, 0x33, 0xC0, 0x89, 0x00, 0x5D, 0xC3}, kCodeForm,
        std::nullopt, "exactly one");
    expect_v2_write_failure(
        "V2 write two stack args",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0x55, 0x0C, 0x33, 0xC0,
         0x89, 0x01, 0x5D, 0xC3},
        kCodeForm, std::nullopt, "exactly one");
    // Negative: general memory read, branch, call, div, unknown op, EBX write,
    // non-zeroing xor, local/arg-slot unsupported forms, FP, prefix.
    expect_v2_write_failure(
        "V2 write general memory read",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0x01, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_write_failure(
        "V2 write branch",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xEB, 0x00, 0x5D, 0xC3},
        kCodeForm, kBase + 6, "branches");
    expect_v2_write_failure(
        "V2 write call",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xE8, 0x00, 0x00, 0x00, 0x00,
         0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 6);
    expect_v2_write_failure(
        "V2 write unknown op",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x0F, 0xAF, 0xC1, 0x5D, 0xC3},
        kCodeOpUnclassified, kBase + 6);
    expect_v2_write_failure(
        "V2 write div",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xF7, 0xF1, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_write_failure(
        "V2 write EBX destination",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0xD8, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_write_failure(
        "V2 write non-zeroing xor",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC1, 0x5D, 0xC3},
        kCodeForm, kBase + 6);
    expect_v2_write_failure(
        "V2 write local read",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0x45, 0xFC, 0x5D, 0xC3},
        kCodeEsp, kBase + 6);
    expect_v2_write_failure(
        "V2 write arg slot store",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x89, 0x45, 0x08, 0x5D, 0xC3},
        kCodeEsp, kBase + 6);
    expect_v2_write_failure(
        "V2 write fld",
        {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0x5D, 0xC3}, kCodeEsp,
        kBase + 3);
    expect_v2_write_failure(
        "V2 write x87 fadd",
        {0x55, 0x8B, 0xEC, 0xD8, 0x00, 0x5D, 0xC3}, kCodeOpUnclassified,
        kBase + 3);
    expect_v2_write_failure(
        "V2 write operand-size prefix",
        {0x55, 0x8B, 0xEC, 0x66, 0x89, 0x01, 0x5D, 0xC3}, kCodeForm,
        kBase + 3);
    // Negative: missing ret and code_base mismatch.
    expect_v2_write_failure(
        "V2 write missing ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x01, 0x5D},
        kCodeForm, std::nullopt, "no ret");
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_write_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
}

// ---- Probe-only V2 write-read (stdcall copy) scope helpers ----------------

bool call_analyze_v2_write_read(std::initializer_list<u8> bytes,
                                guest_ea code_base, guest_ea function_ea,
                                AbiFacts* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_write_read_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_write_read_ok(const char* label,
                                 std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_analyze_v2_write_read(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2WriteReadLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.normal_returns.size() == 1);
    CHECK(out.flags_read == 0);
    return out;
}

Diagnostic expect_v2_write_read_failure(
    const char* label, std::initializer_list<u8> bytes,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok =
        call_analyze_v2_write_read(bytes, kBase, kBase, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read failure code=%s, but "
                     "analysis succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read code=%s, got code=%s "
                     "form=%s reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void expect_v2_write_read_classify_ok(const char* label,
                                      std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_write_read(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read classify success, got "
                     "code=%s reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_write_read_classify_fail(const char* label,
                                        std::initializer_list<u8> bytes,
                                        const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_write_read(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_write_read_classifier() {
    expect_v2_write_read_classify_ok("V2 write-read push ebp", {0x55});
    expect_v2_write_read_classify_ok("V2 write-read pop ebp", {0x5D});
    expect_v2_write_read_classify_ok("V2 write-read mov ebp,esp",
                                     {0x8B, 0xEC});
    expect_v2_write_read_classify_ok("V2 write-read mov eax,[ebp+8]",
                                     {0x8B, 0x45, 0x08});
    expect_v2_write_read_classify_ok("V2 write-read mov ecx,[eax+0Ch]",
                                     {0x8B, 0x48, 0x0C});
    expect_v2_write_read_classify_ok("V2 write-read mov edx,[ebp+0Ch]",
                                     {0x8B, 0x55, 0x0C});
    expect_v2_write_read_classify_ok("V2 write-read mov [edx],ecx",
                                     {0x89, 0x0A});
    expect_v2_write_read_classify_ok("V2 write-read xor eax,eax",
                                     {0x33, 0xC0});
    expect_v2_write_read_classify_ok("V2 write-read mov eax,imm32",
                                     {0xB8, 0x05, 0x00, 0x00, 0x00});
    expect_v2_write_read_classify_ok("V2 write-read nop", {0x90});
    expect_v2_write_read_classify_ok("V2 write-read ret", {0xC3});
    expect_v2_write_read_classify_ok("V2 write-read ret imm16",
                                     {0xC2, 0x08, 0x00});

    expect_v2_write_read_classify_fail("V2 write-read branch", {0xEB, 0x00},
                                       kCodeForm);
    expect_v2_write_read_classify_fail(
        "V2 write-read call", {0xE8, 0x00, 0x00, 0x00, 0x00},
        kCodeOpUnclassified);
    expect_v2_write_read_classify_fail(
        "V2 write-read unknown op imul", {0x0F, 0xAF, 0xC1},
        kCodeOpUnclassified);
    expect_v2_write_read_classify_fail("V2 write-read div", {0xF7, 0xF1},
                                       kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read add", {0x01, 0xC8},
                                       kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read cmp", {0x39, 0xC8},
                                       kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read xor eax,ecx",
                                       {0x33, 0xC1}, kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read movzx byte read",
                                       {0x0F, 0xB6, 0x01}, kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read write EBX",
                                       {0x8B, 0xD8}, kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read push esi", {0x56},
                                       kCodeForm);
    expect_v2_write_read_classify_fail(
        "V2 write-read indexed read", {0x8B, 0x0C, 0x01}, kCodeForm);
    expect_v2_write_read_classify_fail("V2 write-read local read",
                                       {0x8B, 0x45, 0xFC}, kCodeEsp);
    expect_v2_write_read_classify_fail("V2 write-read arg slot store",
                                       {0x89, 0x45, 0x08}, kCodeEsp);
    expect_v2_write_read_classify_fail("V2 write-read fld", {0xD9, 0x00},
                                       kCodeOpUnclassified);
    expect_v2_write_read_classify_fail("V2 write-read operand-size prefix",
                                       {0x66, 0x89, 0x0A}, kCodeForm);
}

void test_v2_write_read_facts() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48,
        0x0C, 0x8B, 0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0,
        0x5D, 0xC2, 0x08, 0x00,
    };

    // Positive: the real 20-byte stdcall copy target: two [ebp+8]/[ebp+0Ch]
    // stack args, one 32-bit general read [eax+0Ch], one 32-bit general store
    // [edx], EAX/ECX/EDX written, xor zeroing, and ret 8.
    {
        const AbiFacts facts =
            expect_v2_write_read_ok("V2 write-read real target", target);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[1].ebp_relative);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 12);
            CHECK(facts.stack_arg_reads[1].width_bits == 32);
        }
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 17u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 8);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.memory_reads.size() == 1);
        if (facts.memory_reads.size() == 1) {
            CHECK(facts.memory_reads[0].ea == kBase + 6u);
            CHECK(facts.memory_reads[0].base == abi::Reg::EAX);
            CHECK(facts.memory_reads[0].disp == 12u);
            CHECK(facts.memory_reads[0].width_bits == 32);
        }
        CHECK(facts.memory_writes.size() == 1);
        if (facts.memory_writes.size() == 1) {
            CHECK(facts.memory_writes[0].ea == kBase + 12u);
            CHECK(facts.memory_writes[0].base == abi::Reg::EDX);
            CHECK(facts.memory_writes[0].disp == 0u);
            CHECK(facts.memory_writes[0].width_bits == 32);
        }
        CHECK(facts.flags_read == 0);
        CHECK(facts.flags_written == codegen::kLogicFlags);
    }

    // Positive: swapped stack-arg read order still records both slots.
    {
        const AbiFacts facts = expect_v2_write_read_ok(
            "V2 write-read swapped stack args",
            {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0x45, 0x08, 0x8B, 0x48,
             0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x08, 0x00});
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_disp == 12);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 8);
        }
    }

    // Negative: wrong ret immediate (ret 4 / plain ret) is rejected by this
    // scope (it requires ret_imm_bytes 8).
    expect_v2_write_read_failure(
        "V2 write-read ret 4",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B, 0x55,
         0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x04, 0x00},
        kCodeForm, kBase + 17u, "ret_imm_bytes == 8");
    expect_v2_write_read_failure(
        "V2 write-read plain ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B, 0x55,
         0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC3},
        kCodeForm, kBase + 17u, "ret_imm_bytes == 8");
    // Negative: exactly two stack args [ebp+8]/[ebp+0Ch] are required.
    expect_v2_write_read_failure(
        "V2 write-read only one stack arg",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x89, 0x08,
         0x33, 0xC0, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "exactly two");
    expect_v2_write_read_failure(
        "V2 write-read third stack arg",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x10, 0x8B, 0x48,
         0x0C, 0x8B, 0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x08,
         0x00},
        kCodeForm, std::nullopt, "exactly two");
    // Negative: exactly one general read and one general write are required.
    expect_v2_write_read_failure(
        "V2 write-read two general reads",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B, 0x50,
         0x0C, 0x8B, 0x45, 0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x08,
         0x00},
        kCodeForm, std::nullopt, "exactly one 32-bit general guest memory read");
    expect_v2_write_read_failure(
        "V2 write-read no general write",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B, 0x55,
         0x0C, 0x33, 0xC0, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "exactly one 32-bit general guest memory write");
    // Negative: call/CFG/unknown op/FP/prefix are rejected.
    expect_v2_write_read_failure(
        "V2 write-read branch",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0x5D, 0xC2, 0x08,
         0x00},
        kCodeForm, kBase + 6u, "branches");
    expect_v2_write_read_failure(
        "V2 write-read call",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xE8, 0x00, 0x00, 0x00, 0x00,
         0x5D, 0xC2, 0x08, 0x00},
        kCodeOpUnclassified, kBase + 6u);
    expect_v2_write_read_failure(
        "V2 write-read unknown op",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x0F, 0xAF, 0xC1, 0x5D, 0xC2,
         0x08, 0x00},
        kCodeOpUnclassified, kBase + 6u);
    expect_v2_write_read_failure(
        "V2 write-read EBX destination",
        {0x55, 0x8B, 0xEC, 0x8B, 0xD8, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, kBase + 3u);
    // Negative: any read-before-write GPR (including EBX/ESI/EDI) is rejected
    // by the facts scope (before ABI/codegen), so the closed scope does not
    // carry entry_live_in forward.
    expect_v2_write_read_failure(
        "V2 write-read entry live-in EBX",
        {0x55, 0x8B, 0xEC, 0x8B, 0xCB, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C,
         0x8B, 0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "entry_live_in");
    expect_v2_write_read_failure(
        "V2 write-read operand-size prefix",
        {0x55, 0x8B, 0xEC, 0x66, 0x89, 0x0A, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, kBase + 3u);
    expect_v2_write_read_failure(
        "V2 write-read fld",
        {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0x5D, 0xC2, 0x08, 0x00},
        kCodeEsp, kBase + 3u);
    // Negative: missing ret and code_base mismatch.
    expect_v2_write_read_failure(
        "V2 write-read missing ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B, 0x55,
         0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D},
        kCodeForm, std::nullopt, "no ret");
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_write_read_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
}

// ---- Probe-only V2 thiscall scope helpers --------------------------------

bool call_analyze_v2_this(std::initializer_list<u8> bytes, guest_ea code_base,
                          guest_ea function_ea, AbiFacts* out,
                          Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_this_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_this_ok(const char* label,
                           std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_analyze_v2_this(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2ThisLeaf);
    CHECK(out.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!out.frame_unknown);
    CHECK(out.arg_address_taken.empty());
    CHECK(out.cfg_blocks.empty());
    CHECK(out.branches.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.normal_returns.size() == 1);
    CHECK(out.flags_read == 0);
    CHECK(out.flags_written == 0);
    CHECK(out.memory_reads.empty());
    return out;
}

Diagnostic expect_v2_this_failure(
    const char* label, std::initializer_list<u8> bytes,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok =
        call_analyze_v2_this(bytes, kBase, kBase, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this failure code=%s, but analysis "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        if (diagnostic.reason.find(reason_substring) == std::string::npos) {
            std::fprintf(stderr,
                         "FAIL %s: reason '%s' does not contain '%s'\n", label,
                         diagnostic.reason.c_str(), reason_substring);
        }
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void expect_v2_this_classify_ok(const char* label,
                                std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_this(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this classify success, got code=%s "
                     "reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_this_classify_fail(const char* label,
                                  std::initializer_list<u8> bytes,
                                  const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_this(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_this_classifier() {
    expect_v2_this_classify_ok("V2 this push ebp", {0x55});
    expect_v2_this_classify_ok("V2 this pop ebp", {0x5D});
    expect_v2_this_classify_ok("V2 this mov ebp,esp", {0x8B, 0xEC});
    expect_v2_this_classify_ok("V2 this mov eax,[ebp+8]",
                               {0x8B, 0x45, 0x08});
    expect_v2_this_classify_ok("V2 this mov edx,[ebp+0Ch]",
                               {0x8B, 0x55, 0x0C});
    expect_v2_this_classify_ok("V2 this mov [ecx+150h],eax",
                               {0x89, 0x81, 0x50, 0x01, 0x00, 0x00});
    expect_v2_this_classify_ok("V2 this mov [ecx+154h],edx",
                               {0x89, 0x91, 0x54, 0x01, 0x00, 0x00});
    expect_v2_this_classify_ok("V2 this mov eax,imm32",
                               {0xB8, 0x05, 0x00, 0x00, 0x00});
    expect_v2_this_classify_ok("V2 this nop", {0x90});
    expect_v2_this_classify_ok("V2 this ret", {0xC3});
    expect_v2_this_classify_ok("V2 this ret imm16",
                               {0xC2, 0x08, 0x00});

    expect_v2_this_classify_fail("V2 this branch", {0xEB, 0x00}, kCodeForm);
    expect_v2_this_classify_fail("V2 this call",
                                 {0xE8, 0x00, 0x00, 0x00, 0x00},
                                 kCodeOpUnclassified);
    expect_v2_this_classify_fail("V2 this unknown op imul",
                                 {0x0F, 0xAF, 0xC1}, kCodeOpUnclassified);
    expect_v2_this_classify_fail("V2 this div", {0xF7, 0xF1}, kCodeForm);
    expect_v2_this_classify_fail("V2 this add", {0x01, 0xC8}, kCodeForm);
    expect_v2_this_classify_fail("V2 this cmp", {0x39, 0xC8}, kCodeForm);
    expect_v2_this_classify_fail("V2 this general memory read",
                                 {0x8B, 0x08}, kCodeForm);
    expect_v2_this_classify_fail("V2 this write EBX", {0x8B, 0xD8},
                                 kCodeForm);
    expect_v2_this_classify_fail("V2 this push esi", {0x56}, kCodeForm);
    expect_v2_this_classify_fail("V2 this indexed read",
                                 {0x8B, 0x0C, 0x01}, kCodeForm);
    expect_v2_this_classify_fail("V2 this local read", {0x8B, 0x45, 0xFC},
                                 kCodeEsp);
    expect_v2_this_classify_fail("V2 this arg slot store",
                                 {0x89, 0x45, 0x08}, kCodeEsp);
    expect_v2_this_classify_fail("V2 this fld", {0xD9, 0x00},
                                 kCodeOpUnclassified);
    expect_v2_this_classify_fail("V2 this operand-size prefix",
                                 {0x66, 0x89, 0x81, 0x50, 0x01, 0x00, 0x00},
                                 kCodeForm);
}

void test_v2_this_facts() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
        0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
        0xC2, 0x08, 0x00,
    };

    // Positive: real 25-byte thiscall setter target: ECX is the incoming this
    // pointer (and only entry live-in), two [ebp+8]/[ebp+0Ch] stack args, two
    // 32-bit stores at ECX+0x150/0x154, EAX/EDX written, ret imm 8.
    {
        const AbiFacts facts = expect_v2_this_ok("V2 this real target", target);
        CHECK(facts.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX)));
        CHECK(!facts.exit_writes.contains(abi::Reg::ECX));
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_relative);
            CHECK(facts.stack_arg_reads[0].ebp_disp == 8);
            CHECK(facts.stack_arg_reads[0].width_bits == 32);
            CHECK(facts.stack_arg_reads[1].ebp_relative);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 12);
            CHECK(facts.stack_arg_reads[1].width_bits == 32);
        }
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 22u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 8);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.memory_reads.empty());
        CHECK(facts.memory_writes.size() == 2);
        if (facts.memory_writes.size() == 2) {
            CHECK(facts.memory_writes[0].ea == kBase + 9u);
            CHECK(facts.memory_writes[0].base == abi::Reg::ECX);
            CHECK(facts.memory_writes[0].disp == 0x150u);
            CHECK(facts.memory_writes[0].width_bits == 32);
            CHECK(facts.memory_writes[1].ea == kBase + 15u);
            CHECK(facts.memory_writes[1].base == abi::Reg::ECX);
            CHECK(facts.memory_writes[1].disp == 0x154u);
            CHECK(facts.memory_writes[1].width_bits == 32);
        }
    }

    // Positive: swapped stack-arg read order still records both slots and the
    // ECX stores.
    {
        const AbiFacts facts = expect_v2_this_ok(
            "V2 this swapped stack args",
            {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0x45, 0x08, 0x89, 0x81,
             0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
             0xC2, 0x08, 0x00});
        CHECK(facts.stack_arg_reads.size() == 2);
        if (facts.stack_arg_reads.size() == 2) {
            CHECK(facts.stack_arg_reads[0].ebp_disp == 12);
            CHECK(facts.stack_arg_reads[1].ebp_disp == 8);
        }
    }

    // Negative: no ECX this base (stores use EAX) is rejected.
    expect_v2_this_failure(
        "V2 this no this base",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x80,
         0x50, 0x01, 0x00, 0x00, 0x89, 0x82, 0x54, 0x01, 0x00, 0x00, 0x5D,
         0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "ECX this pointer");
    // Negative: an additional entry live-in (EBX) is a second register input,
    // not part of this closed thiscall shape.
    expect_v2_this_failure(
        "V2 this extra EBX live-in",
        {0x55, 0x8B, 0xEC, 0x8B, 0xC3, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C,
         0x89, 0x81, 0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00,
         0x00, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "ECX as the only GPR read before write");
    // Negative: ECX is read (mov ecx,ecx) but the stores are based on EDX
    // instead of this; rejected by the facts write-base check.
    expect_v2_this_failure(
        "V2 this store base EDX",
        {0x55, 0x8B, 0xEC, 0x8B, 0xC9, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C,
         0x89, 0x82, 0x50, 0x01, 0x00, 0x00, 0x89, 0x92, 0x54, 0x01, 0x00,
         0x00, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "ECX this pointer");
    // Negative: wrong ret immediate (ret 4 / plain ret).
    expect_v2_this_failure(
        "V2 this ret 4",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
         0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
         0xC2, 0x04, 0x00},
        kCodeForm, kBase + 22u, "ret_imm_bytes == 8");
    expect_v2_this_failure(
        "V2 this plain ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
         0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
         0xC3},
        kCodeForm, kBase + 22u, "ret_imm_bytes == 8");
    // Negative: exactly two stack args [ebp+8]/[ebp+0Ch] are required.
    expect_v2_this_failure(
        "V2 this only one stack arg",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x81, 0x50, 0x01, 0x00,
         0x00, 0x89, 0x81, 0x54, 0x01, 0x00, 0x00, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "exactly two");
    expect_v2_this_failure(
        "V2 this third stack arg",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x8B, 0x4D,
         0x10, 0x89, 0x81, 0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01,
         0x00, 0x00, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "exactly two");
    // Negative: exactly two ECX-based stores are required.
    expect_v2_this_failure(
        "V2 this one store",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
         0x50, 0x01, 0x00, 0x00, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "exactly two 32-bit general guest memory writes");
    expect_v2_this_failure(
        "V2 this three stores",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
         0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x89,
         0x91, 0x58, 0x01, 0x00, 0x00, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, std::nullopt, "exactly two 32-bit general guest memory writes");
    // Negative: call/branch/unknown op/general read are rejected.
    expect_v2_this_failure(
        "V2 this branch",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0x5D, 0xC2, 0x08,
         0x00},
        kCodeForm, kBase + 6u);
    expect_v2_this_failure(
        "V2 this call",
        {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC2, 0x08,
         0x00},
        kCodeOpUnclassified, kBase + 3u);
    expect_v2_this_failure(
        "V2 this unknown op",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x0F, 0xAF, 0xC1, 0x5D, 0xC2,
         0x08, 0x00},
        kCodeOpUnclassified, kBase + 6u);
    expect_v2_this_failure(
        "V2 this general memory read",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x5D, 0xC2, 0x08,
         0x00},
        kCodeForm, kBase + 6u, "general guest memory reads are rejected");
    // Negative: EBX destination and prefixes are rejected.
    expect_v2_this_failure(
        "V2 this EBX destination",
        {0x55, 0x8B, 0xEC, 0x8B, 0xD8, 0x5D, 0xC2, 0x08, 0x00},
        kCodeForm, kBase + 3u);
    expect_v2_this_failure(
        "V2 this operand-size prefix",
        {0x55, 0x8B, 0xEC, 0x66, 0x89, 0x81, 0x50, 0x01, 0x00, 0x00, 0x5D,
         0xC2, 0x08, 0x00},
        kCodeForm, kBase + 3u);
    // Negative: EAX must be defined for the I32/EAX return.
    expect_v2_this_failure(
        "V2 this EAX undefined",
        {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x91,
         0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
         0xC2, 0x08, 0x00},
        kCodeUndef, kBase + 22u, "EAX");
    // Negative: missing ret and code_base mismatch.
    expect_v2_this_failure(
        "V2 this missing ret",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
         0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D},
        kCodeForm, std::nullopt, "no ret");
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const bool ok = codegen::analyze_v2_this_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
}

// ---- Probe-only V2 fastcall frameless scope helpers -----------------------

bool call_analyze_v2_fastcall(std::initializer_list<u8> bytes,
                              guest_ea code_base, guest_ea function_ea,
                              AbiFacts* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::analyze_v2_fastcall_facts(
        std::span<const u8>(code.data(), code.size()), code_base, function_ea,
        out, diagnostic);
}

AbiFacts expect_v2_fastcall_ok(const char* label,
                               std::initializer_list<u8> bytes) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_analyze_v2_fastcall(bytes, kBase, kBase, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(out.scope == AbiFactsScope::V2FastcallLeaf);
    CHECK(out.stack_base_model == StackBaseModel::NoStackAccess);
    CHECK(!out.frame_unknown);
    CHECK(out.entry_live_in == abi::RegSet::of(abi::Reg::ECX));
    CHECK(out.arg_address_taken.empty());
    CHECK(out.saved_restored.empty());
    CHECK(out.stack_arg_reads.empty());
    CHECK(out.memory_reads.empty());
    CHECK(out.memory_writes.empty());
    CHECK(out.normal_returns.size() == 1);
    return out;
}

Diagnostic expect_v2_fastcall_failure(
    const char* label, std::initializer_list<u8> bytes,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    AbiFacts out = sentinel_facts();
    Diagnostic diagnostic;
    const bool ok =
        call_analyze_v2_fastcall(bytes, kBase, kBase, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall failure code=%s, but "
                     "analysis succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(same_facts(out, sentinel_facts()));
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall code=%s, got code=%s "
                     "form=%s reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == kBase);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        if (diagnostic.reason.find(reason_substring) == std::string::npos) {
            std::fprintf(stderr,
                         "FAIL %s: reason '%s' does not contain '%s'\n", label,
                         diagnostic.reason.c_str(), reason_substring);
        }
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void expect_v2_fastcall_classify_ok(const char* label,
                                    std::initializer_list<u8> bytes) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_fastcall(decoded.insn.value(), {}, kBase);
    if (!result.ok()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall classify success, got "
                     "code=%s reason=%s\n",
                     label, result.diagnostic->code.c_str(),
                     result.diagnostic->reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(result.facts.has_value());
}

void expect_v2_fastcall_classify_fail(const char* label,
                                      std::initializer_list<u8> bytes,
                                      const char* expected_code) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success\n", label);
        ++g_failures;
        return;
    }
    const codegen::ClassifyResult result =
        codegen::classify_v2_fastcall(decoded.insn.value(), {}, kBase);
    if (result.ok() || !result.diagnostic.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall classify failure code=%s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    CHECK(result.diagnostic->code == expected_code);
}

void test_v2_fastcall_classifier() {
    expect_v2_fastcall_classify_ok("V2 fastcall xor eax,eax", {0x33, 0xC0});
    expect_v2_fastcall_classify_ok("V2 fastcall test ecx,ecx", {0x85, 0xC9});
    expect_v2_fastcall_classify_ok("V2 fastcall mov edx,ecx", {0x8B, 0xD1});
    expect_v2_fastcall_classify_ok("V2 fastcall and edx,1",
                                   {0x83, 0xE2, 0x01});
    expect_v2_fastcall_classify_ok("V2 fastcall add eax,edx", {0x03, 0xC2});
    expect_v2_fastcall_classify_ok("V2 fastcall inc eax", {0x40});
    expect_v2_fastcall_classify_ok("V2 fastcall inc ecx", {0x41});
    expect_v2_fastcall_classify_ok("V2 fastcall inc edx", {0x42});
    expect_v2_fastcall_classify_ok("V2 fastcall shr ecx,1", {0xD1, 0xE9});
    expect_v2_fastcall_classify_ok("V2 fastcall shr ecx,0",
                                   {0xC1, 0xE9, 0x00});
    expect_v2_fastcall_classify_ok("V2 fastcall jz", {0x74, 0x0B});
    expect_v2_fastcall_classify_ok("V2 fastcall jnz", {0x75, 0xF5});
    expect_v2_fastcall_classify_ok("V2 fastcall jmp", {0xEB, 0x00});
    expect_v2_fastcall_classify_ok("V2 fastcall mov eax,imm32",
                                   {0xB8, 0x05, 0x00, 0x00, 0x00});
    expect_v2_fastcall_classify_ok("V2 fastcall nop", {0x90});
    expect_v2_fastcall_classify_ok("V2 fastcall ret", {0xC3});
    expect_v2_fastcall_classify_ok("V2 fastcall ret imm16",
                                   {0xC2, 0x08, 0x00});

    expect_v2_fastcall_classify_fail("V2 fastcall push ebp", {0x55}, kCodeEsp);
    expect_v2_fastcall_classify_fail("V2 fastcall mov ebp,esp",
                                     {0x8B, 0xEC}, kCodeEsp);
    expect_v2_fastcall_classify_fail("V2 fastcall [ebp+8] read",
                                     {0x8B, 0x45, 0x08}, kCodeEsp);
    expect_v2_fastcall_classify_fail("V2 fastcall memory write",
                                     {0x89, 0x01}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall memory read",
                                     {0x8B, 0x01}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall call",
                                     {0xE8, 0x00, 0x00, 0x00, 0x00},
                                     kCodeOpUnclassified);
    expect_v2_fastcall_classify_fail("V2 fastcall imul",
                                     {0x0F, 0xAF, 0xC1},
                                     kCodeOpUnclassified);
    expect_v2_fastcall_classify_fail("V2 fastcall movzx",
                                     {0x0F, 0xB6, 0xC1}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall div", {0xF7, 0xF1},
                                     kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall cmp", {0x39, 0xC8},
                                     kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall EBX write",
                                     {0x8B, 0xD8}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall EBX read",
                                     {0x8B, 0xC3}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall push esi", {0x56},
                                     kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall inc ebx", {0x43},
                                     kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall inc [eax]",
                                     {0xFF, 0x00}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall inc with prefix",
                                     {0x66, 0x40}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall shl", {0xD1, 0xE0},
                                     kCodeOpUnclassified);
    expect_v2_fastcall_classify_fail("V2 fastcall lea", {0x8D, 0x04, 0x11},
                                     kCodeOpUnclassified);
    expect_v2_fastcall_classify_fail("V2 fastcall fld", {0xD9, 0x00},
                                     kCodeOpUnclassified);
    expect_v2_fastcall_classify_fail("V2 fastcall shr by cl", {0xD3, 0xE9},
                                     kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall js condition",
                                     {0x78, 0x00}, kCodeForm);
    expect_v2_fastcall_classify_fail("V2 fastcall operand-size prefix",
                                     {0x66, 0x89, 0xC8}, kCodeForm);
}

void test_v2_fastcall_facts() {
    // Classifier flag facts for INC: PF/AF/ZF/SF/OF written, CF unchanged.
    {
        const std::vector<u8> inc_bytes{0x40};
        const codegen::DecodeResult decoded = codegen::decode_instruction(
            std::span<const u8>(inc_bytes.data(), inc_bytes.size()), kBase);
        CHECK(decoded.ok());
        const codegen::ClassifyResult classified =
            codegen::classify_v2_fastcall(decoded.insn.value(), {}, kBase);
        CHECK(classified.ok());
        if (classified.facts.has_value()) {
            CHECK(classified.facts->flags.written ==
                  (codegen::kArithmeticFlags & ~codegen::kFlagCf));
        }
    }

    const std::initializer_list<u8> target = {
        0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83,
        0xE2, 0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5, 0xC3,
    };

    // Positive: real 18-byte popcount target: ECX is the sole entry live-in
    // (fastcall register parameter), EAX/ECX/EDX are written, ZF is read by
    // jz/jnz and CF+ZF are written, one plain ret, frameless NoStackAccess.
    {
        const AbiFacts facts = expect_v2_fastcall_ok("V2 fastcall target", target);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX)
                   .with(abi::Reg::ECX)
                   .with(abi::Reg::EDX)));
        CHECK(facts.flags_read == codegen::kFlagZf);
        CHECK(facts.flags_written ==
              (codegen::kFlagCf | codegen::kFlagZf));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 17u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.cfg_blocks.size() == 3);
        if (facts.cfg_blocks.size() == 3) {
            CHECK(facts.cfg_blocks[0].begin == kBase);
            CHECK(facts.cfg_blocks[0].end == kBase + 6u);
            CHECK(facts.cfg_blocks[1].begin == kBase + 6u);
            CHECK(facts.cfg_blocks[1].end == kBase + 17u);
            CHECK(facts.cfg_blocks[2].begin == kBase + 17u);
            CHECK(facts.cfg_blocks[2].end == kBase + 18u);
        }
        CHECK(facts.branches.size() == 2);
        if (facts.branches.size() == 2) {
            CHECK(facts.branches[0].ea == kBase + 4u);
            CHECK(facts.branches[0].target == kBase + 17u);
            CHECK(facts.branches[0].conditional);
            CHECK(facts.branches[0].condition == codegen::Cond::E);
            CHECK(facts.branches[1].ea == kBase + 15u);
            CHECK(facts.branches[1].target == kBase + 6u);
            CHECK(facts.branches[1].conditional);
            CHECK(facts.branches[1].condition == codegen::Cond::Ne);
        }
    }

    // Positive: real 12-byte bit-length target with `inc eax`: ECX is the
    // sole entry live-in, EAX/ECX are written (EDX is untouched), ZF is read
    // by jz/jnz and CF+ZF are written (INC writes ZF but not CF), one plain
    // ret, frameless NoStackAccess.
    {
        const std::initializer_list<u8> bitlength = {
            0x33, 0xC0, 0x85, 0xC9, 0x74, 0x05, 0x40,
            0xD1, 0xE9, 0x75, 0xFB, 0xC3,
        };
        const AbiFacts facts =
            expect_v2_fastcall_ok("V2 fastcall bit-length target", bitlength);
        CHECK(facts.exit_writes ==
              (abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX)));
        CHECK(facts.flags_read == codegen::kFlagZf);
        CHECK(facts.flags_written ==
              (codegen::kFlagCf | codegen::kFlagZf));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kBase + 11u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
            CHECK(!facts.normal_returns[0].tail_jump);
        }
        CHECK(facts.cfg_blocks.size() == 3);
        if (facts.cfg_blocks.size() == 3) {
            CHECK(facts.cfg_blocks[0].begin == kBase);
            CHECK(facts.cfg_blocks[0].end == kBase + 6u);
            CHECK(facts.cfg_blocks[1].begin == kBase + 6u);
            CHECK(facts.cfg_blocks[1].end == kBase + 11u);
            CHECK(facts.cfg_blocks[2].begin == kBase + 11u);
            CHECK(facts.cfg_blocks[2].end == kBase + 12u);
        }
        CHECK(facts.branches.size() == 2);
        if (facts.branches.size() == 2) {
            CHECK(facts.branches[0].ea == kBase + 4u);
            CHECK(facts.branches[0].target == kBase + 11u);
            CHECK(facts.branches[0].conditional);
            CHECK(facts.branches[0].condition == codegen::Cond::E);
            CHECK(facts.branches[1].ea == kBase + 9u);
            CHECK(facts.branches[1].target == kBase + 6u);
            CHECK(facts.branches[1].conditional);
            CHECK(facts.branches[1].condition == codegen::Cond::Ne);
        }
    }

    // Positive: INC defines ZF for the following jz. mov eax,ecx defines EAX
    // without writing flags; inc leaves CF untouched (not read here).
    {
        const AbiFacts facts = expect_v2_fastcall_ok(
            "V2 fastcall inc defines ZF",
            {0x8B, 0xC1, 0x40, 0x74, 0x00, 0xC3});
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.flags_read == codegen::kFlagZf);
        CHECK(facts.flags_written == codegen::kFlagZf);
    }

    // Negative: INC does not write CF. With no earlier flag writer, the jb
    // after inc reads an undefined CF and must fail rather than being
    // satisfied by the increment.
    expect_v2_fastcall_failure(
        "V2 fastcall inc does not define CF",
        {0x8B, 0xC1, 0x40, 0x72, 0x00, 0xC3}, kCodeUndef, kBase + 3u,
        "jcc condition");
    // Negative: inc eax before EAX is defined is an extra entry live-in, and
    // inc [mem]/inc ebx are outside the closed value forms.
    expect_v2_fastcall_failure("V2 fastcall inc undefined EAX",
                               {0x85, 0xC9, 0x40, 0xC3}, kCodeForm,
                               std::nullopt, "ECX as the only GPR");
    expect_v2_fastcall_failure("V2 fastcall inc memory",
                               {0x85, 0xC9, 0xFF, 0x00, 0xC3}, kCodeForm,
                               kBase + 2u);
    expect_v2_fastcall_failure("V2 fastcall inc EBX",
                               {0x85, 0xC9, 0x43, 0xC3}, kCodeForm,
                               kBase + 2u);

    // Positive: SHR count 0 leaves flags unchanged, so jnz sees ZF from the
    // earlier test. EAX is written after the branch join; ECX is read only.
    {
        const AbiFacts facts = expect_v2_fastcall_ok(
            "V2 fastcall shr count zero keeps flags",
            {0x85, 0xC9, 0xC1, 0xE9, 0x00, 0x75, 0x00, 0x33, 0xC0,
             0xC3});
        CHECK(facts.exit_writes == abi::RegSet::of(abi::Reg::EAX));
        CHECK(facts.flags_read == codegen::kFlagZf);
        CHECK(facts.flags_written ==
              (codegen::kFlagCf | codegen::kFlagZf));
    }

    // Negative: the closed single-ECX probe scope requires ECX as the sole
    // incoming register value; a body that never reads ECX is not this
    // closed single-ECX equivalence class.
    expect_v2_fastcall_failure("V2 fastcall no ECX read",
                               {0x33, 0xC0, 0xC3}, kCodeForm, std::nullopt,
                               "ECX as the only GPR");
    expect_v2_fastcall_failure(
        "V2 fastcall extra EAX live-in",
        {0x85, 0xC0, 0x89, 0xC1, 0x33, 0xC0, 0xC3}, kCodeForm, std::nullopt,
        "ECX as the only GPR");
    // Frameless: any EBP/ESP use is rejected.
    expect_v2_fastcall_failure("V2 fastcall push ebp", {0x55, 0xC3}, kCodeEsp,
                               kBase);
    expect_v2_fastcall_failure("V2 fastcall [ebp+8] read",
                               {0x8B, 0x45, 0x08, 0xC3}, kCodeEsp, kBase);
    // No calls/unknown ops/memory/EBX/prefixes.
    expect_v2_fastcall_failure(
        "V2 fastcall call",
        {0x33, 0xC0, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3},
        kCodeOpUnclassified, kBase + 2u);
    expect_v2_fastcall_failure("V2 fastcall unknown op",
                               {0x0F, 0xAF, 0xC1, 0xC3}, kCodeOpUnclassified,
                               kBase);
    expect_v2_fastcall_failure("V2 fastcall memory write",
                               {0x89, 0x01, 0xC3}, kCodeForm, kBase);
    expect_v2_fastcall_failure("V2 fastcall memory read",
                               {0x8B, 0x01, 0xC3}, kCodeForm, kBase);
    expect_v2_fastcall_failure("V2 fastcall EBX write",
                               {0x8B, 0xD8, 0xC3}, kCodeForm, kBase);
    expect_v2_fastcall_failure("V2 fastcall prefix",
                               {0x66, 0x89, 0xC8, 0xC3}, kCodeForm, kBase);
    // Undefined flags/EAX.
    expect_v2_fastcall_failure("V2 fastcall jz before flags",
                               {0x74, 0x00, 0xC3}, kCodeUndef, kBase);
    expect_v2_fastcall_failure(
        "V2 fastcall shr count zero jnz without earlier flags",
        {0xC1, 0xE9, 0x00, 0x75, 0x00, 0xC3}, kCodeUndef, kBase + 3u);
    expect_v2_fastcall_failure("V2 fastcall ret without EAX",
                               {0x85, 0xC9, 0xC3}, kCodeUndef, kBase + 2u);
    // CFG/return shape: two returns, missing ret, ret imm, bad targets.
    expect_v2_fastcall_failure(
        "V2 fastcall two returns",
        {0x85, 0xC9, 0x74, 0x03, 0x33, 0xC0, 0xC3, 0x33, 0xC0, 0xC3},
        kCodeForm, std::nullopt, "exactly one normal return");
    expect_v2_fastcall_failure("V2 fastcall no ret",
                               {0x85, 0xC9, 0xEB, 0xFE}, kCodeForm,
                               std::nullopt, "exactly one normal return");
    expect_v2_fastcall_failure(
        "V2 fastcall ret imm",
        {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83, 0xE2, 0x01,
         0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5, 0xC2, 0x04, 0x00},
        kCodeForm, kBase + 17u, "plain ret with ret_imm 0");
    expect_v2_fastcall_failure("V2 fastcall branch outside",
                               {0x85, 0xC9, 0x74, 0x7F, 0xC3}, kCodeForm,
                               kBase + 2u);
    expect_v2_fastcall_failure(
        "V2 fastcall branch not at instruction boundary",
        {0x85, 0xC9, 0x74, 0x02, 0x90, 0x33, 0xC0, 0xC3}, kCodeForm,
        kBase + 2u);
    // code_base must equal function_ea.
    {
        AbiFacts out = sentinel_facts();
        Diagnostic diagnostic;
        const std::vector<u8> code{0x33, 0xC0, 0xC3};
        const bool ok = codegen::analyze_v2_fastcall_facts(
            std::span<const u8>(code.data(), code.size()), kBase + 0x10, kBase,
            &out, &diagnostic);
        CHECK(!ok);
        CHECK(same_facts(out, sentinel_facts()));
        CHECK(diagnostic.code == kCodeLayout);
    }
}


// Old closed tables must keep rejecting the new Op::Inc, just as they rejected
// INC before it was normalized (op_unclassified).
void test_v2_fastcall_old_scopes_reject_inc() {
    const std::vector<u8> code{0x40};
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL old scopes inc: expected decode success\n");
        ++g_failures;
        return;
    }
    const codegen::DecodedInsn& insn = decoded.insn.value();
    CHECK(insn.op == codegen::Op::Inc);
    auto expect_reject = [&](const char* label, const codegen::ClassifyResult& r) {
        CHECK(!r.ok());
        if (r.ok() || !r.diagnostic.has_value()) {
            std::fprintf(stderr,
                         "FAIL old scope %s: expected INC rejection\n", label);
            ++g_failures;
            return;
        }
        CHECK(r.diagnostic->code == kCodeOpUnclassified);
    };
    expect_reject("V1", codegen::classify_v1(insn, {}, kBase));
    expect_reject("V2 simple frame",
                  codegen::classify_v2_simple_frame(insn, {}, kBase));
    expect_reject("V2 memory", codegen::classify_v2_memory(insn, {}, kBase));
    expect_reject("V2 flag", codegen::classify_v2_flag(insn, {}, kBase));
    expect_reject("V2 i64", codegen::classify_v2_i64(insn, {}, kBase));
    expect_reject("V2 shift", codegen::classify_v2_shift(insn, {}, kBase));
    expect_reject("V2 fp", codegen::classify_v2_fp(insn, {}, kBase));
    expect_reject("V2 write", codegen::classify_v2_write(insn, {}, kBase));
    expect_reject("V2 write-read",
                  codegen::classify_v2_write_read(insn, {}, kBase));
    expect_reject("V2 this", codegen::classify_v2_this(insn, {}, kBase));
    expect_reject("V3 cfg", codegen::classify_v3_cfg(insn, {}, kBase));
}

// Old closed tables must keep rejecting the new Op::Shr, just as they rejected
// SHR before it was normalized (op_unclassified).
void test_v2_fastcall_old_scopes_reject_shr() {
    const std::vector<u8> code{0xD1, 0xE9};
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(code.data(), code.size()), kBase);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL old scopes: expected decode success\n");
        ++g_failures;
        return;
    }
    const codegen::DecodedInsn& insn = decoded.insn.value();
    CHECK(insn.op == codegen::Op::Shr);
    auto expect_reject = [&](const char* label, const codegen::ClassifyResult& r) {
        CHECK(!r.ok());
        if (r.ok() || !r.diagnostic.has_value()) {
            std::fprintf(stderr,
                         "FAIL old scope %s: expected SHR rejection\n", label);
            ++g_failures;
            return;
        }
        CHECK(r.diagnostic->code == kCodeOpUnclassified);
    };
    expect_reject("V1", codegen::classify_v1(insn, {}, kBase));
    expect_reject("V2 simple frame",
                  codegen::classify_v2_simple_frame(insn, {}, kBase));
    expect_reject("V2 memory", codegen::classify_v2_memory(insn, {}, kBase));
    expect_reject("V2 flag", codegen::classify_v2_flag(insn, {}, kBase));
    expect_reject("V2 i64", codegen::classify_v2_i64(insn, {}, kBase));
    expect_reject("V2 shift", codegen::classify_v2_shift(insn, {}, kBase));
    expect_reject("V2 fp", codegen::classify_v2_fp(insn, {}, kBase));
    expect_reject("V2 write", codegen::classify_v2_write(insn, {}, kBase));
    expect_reject("V2 write-read",
                  codegen::classify_v2_write_read(insn, {}, kBase));
    expect_reject("V2 this", codegen::classify_v2_this(insn, {}, kBase));
    expect_reject("V3 cfg", codegen::classify_v3_cfg(insn, {}, kBase));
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

    test_v2_simple_frame_facts();
    test_v2_memory_classifier();
    test_v2_memory_facts();
    test_v2_flag_classifier();
    test_v2_flag_facts();
    test_v2_i64_classifier();
    test_v2_i64_facts();
    test_v2_shift_classifier();
    test_v2_shift_facts();
    test_v2_fp_classifier();
    test_v2_fp_facts();
    test_v2_write_classifier();
    test_v2_write_facts();
    test_v2_write_read_classifier();
    test_v2_write_read_facts();
    test_v2_this_classifier();
    test_v2_this_facts();
    test_v2_fastcall_classifier();
    test_v2_fastcall_facts();
    test_v2_fastcall_old_scopes_reject_inc();
    test_v2_fastcall_old_scopes_reject_shr();

    std::printf("abi facts probe: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
