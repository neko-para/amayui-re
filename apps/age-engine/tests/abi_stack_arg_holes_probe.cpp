// Module 02 slice 02-M1a probe: generic stack-argument geometry (read-slot
// holes and stack_arg_bytes) for the shared ABI inference.
//
// Design 02 §2.4.3:
//   - Location::stack_off is a stack parameter's real EBP displacement
//     relative to the first stack-argument slot (standard EBP frame:
//     arg0 = [ebp+8]); a hole between read slots is preserved
//     (reads at [ebp+8]/[ebp+0x10]/[ebp+0x14] -> stack_off 0/8/12,
//     not the old compacted 0/4/8).
//   - stack_arg_bytes = max_read_end - arg0_offset (a read's end is its EBP
//     displacement plus its width, rounded up to a 4-byte stack slot), not
//     parameter_count * 4; the nonzero ret_imm cleanup cross-check stays live
//     (ret_imm 12 is rejected for the 16-byte span, and an old-style
//     count*4 ret_imm 8 is rejected for gapped reads).
//   - The contiguous [ebp+8]/[ebp+0xC] + ret_imm 8 shape still yields
//     stack_off 0/4 with Callee cleanup 8 (anti-regression).
//
// Synthetic AbiFacts/AbiEvidence only: no game, saves, corpus or guest bytes.
// The shared generic path (infer_guest_abi + make_shared_cfg_abi_policy) is
// called directly; the legacy closed-scope wrappers and their assertions are
// unchanged and remain covered by the existing age-engine-abi-inference probe.

#include "abi/abi_inference.h"
#include "codegen/abi_facts.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace {

namespace abi = age::engine::abi;
namespace codegen = age::engine::codegen;

using age::engine::guest_ea;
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
// completely untouched (the same failure contract as the other probes).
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

// Baseline for the shared generic path: a known standard EBP frame, empty
// entry live-in, EAX/ECX/EDX exit writes, and one normal return whose ret imm
// is filled in by each case. The legacy closed-scope selector (`scope`) is
// not part of AbiEvidence and is not consulted by infer_guest_abi.
codegen::AbiFacts base_facts() {
    codegen::AbiFacts facts;
    facts.scope = codegen::AbiFactsScope::Unanalyzed;
    facts.entry_live_in = abi::RegSet{};
    facts.exit_writes = abi::RegSet::of(abi::Reg::EAX)
                            .with(abi::Reg::ECX)
                            .with(abi::Reg::EDX);
    codegen::NormalReturn normal_return;
    normal_return.ea = 0x401010;
    normal_return.ret_imm_bytes = 0;
    normal_return.tail_jump = false;
    facts.normal_returns.push_back(normal_return);
    facts.stack_base_model = codegen::StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    return facts;
}

// Mirrors the library's facts -> evidence mapping (the shared generic path
// consumes AbiEvidence, not the legacy closed-scope wrappers).
abi::AbiEvidence evidence_from_facts(const codegen::AbiFacts& facts) {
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

bool infer(const codegen::AbiFacts& facts, abi::EcxRole ecx_role,
           abi::GuestAbi* out, abi::AbiInferenceError* error) {
    const abi::AbiEvidence evidence = evidence_from_facts(facts);
    const abi::AbiInferencePolicy policy =
        abi::make_shared_cfg_abi_policy(ecx_role);
    return abi::infer_guest_abi(evidence, policy, out, error);
}

abi::GuestAbi expect_success(const char* label,
                             const codegen::AbiFacts& facts,
                             abi::EcxRole ecx_role = abi::EcxRole::NotAParameter) {
    abi::GuestAbi out = sentinel_abi();
    abi::AbiInferenceError error;
    if (!infer(facts, ecx_role, &out, &error)) {
        std::fprintf(stderr, "FAIL %s: infer_guest_abi failed form=%s reason=%s\n",
                     label, error.form.c_str(), error.reason.c_str());
        ++g_failures;
        return sentinel_abi();
    }
    return out;
}

void expect_failure(const char* label, const codegen::AbiFacts& facts,
                    const char* expected_form) {
    abi::GuestAbi out = sentinel_abi();
    abi::AbiInferenceError error;
    const bool ok =
        infer(facts, abi::EcxRole::NotAParameter, &out, &error);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected inference failure, got success\n",
                     label);
        ++g_failures;
        return;
    }
    CHECK(error.form == expected_form);
    CHECK(!error.reason.empty());
    CHECK(same_abi(out, sentinel_abi()));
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

void expect_i32_eax_return(const abi::GuestAbi& abi) {
    CHECK(abi.id == abi::kUnknownAbi);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
}

// 1. Three read slots with a hole ([ebp+8]/[ebp+0x10]/[ebp+0x14]) and
// ret_imm 16: three I32 parameters at stack_off 0/8/12, Callee cleanup with
// ret_imm 16, I32/EAX return, this_unused following the input live-in.
void test_holes_ret_imm_16_success() {
    codegen::AbiFacts facts = base_facts();
    facts.stack_arg_reads = {stack_read(8), stack_read(0x10),
                             stack_read(0x14)};
    facts.normal_returns[0].ret_imm_bytes = 16;
    facts.saved_restored = {
        saved_restored(abi::Reg::EBX, 0x401001, 0x40100D),
        saved_restored(abi::Reg::ESI, 0x401002, 0x40100E),
        saved_restored(abi::Reg::EDI, 0x401003, 0x40100F),
    };

    const abi::GuestAbi abi = expect_success("holes ret_imm 16", facts);
    expect_i32_eax_return(abi);
    CHECK(abi.this_loc.kind == abi::Location::Kind::None);
    CHECK(abi.this_loc.reg == abi::Reg::NONE);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == 3);
    CHECK(abi.params.size() == 3);
    if (abi.params.size() == 3) {
        expect_stack_param(abi.params[0], 0, 0);
        expect_stack_param(abi.params[1], 1, 8);
        expect_stack_param(abi.params[2], 2, 12);
    }
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(abi.cleanup.ret_imm_bytes == 16);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.writes == (abi::RegSet::of(abi::Reg::EAX)
                             .with(abi::Reg::ECX)
                             .with(abi::Reg::EDX)));

    // this_unused follows the input: with ECX live-in and the ECX this role
    // the same hole geometry is kept for the stack parameters.
    codegen::AbiFacts this_facts = facts;
    this_facts.entry_live_in = abi::RegSet::of(abi::Reg::ECX);
    const abi::GuestAbi this_abi =
        expect_success("holes ret_imm 16 with ECX this", this_facts,
                       abi::EcxRole::ThisParameter);
    CHECK(!this_abi.this_unused);
    CHECK(this_abi.this_loc.kind == abi::Location::Kind::Reg);
    CHECK(this_abi.this_loc.reg == abi::Reg::ECX);
    CHECK(this_abi.params_count == 4);
    CHECK(this_abi.params.size() == 4);
    if (this_abi.params.size() == 4) {
        CHECK(this_abi.params[0].is_this);
        CHECK(this_abi.params[0].loc.kind == abi::Location::Kind::Reg);
        CHECK(this_abi.params[0].loc.reg == abi::Reg::ECX);
        expect_stack_param(this_abi.params[1], 1, 0);
        expect_stack_param(this_abi.params[2], 2, 8);
        expect_stack_param(this_abi.params[3], 3, 12);
    }
}

// 2. The same read slots with ret_imm 12 must still be rejected: the real
// stack-argument span is 16 bytes, so the ret_imm cross-check remains live.
void test_holes_ret_imm_12_rejected() {
    codegen::AbiFacts facts = base_facts();
    facts.stack_arg_reads = {stack_read(8), stack_read(0x10),
                             stack_read(0x14)};
    facts.normal_returns[0].ret_imm_bytes = 12;
    expect_failure("holes ret_imm 12", facts, "facts_ret_imm_bytes");
}

// 3. Contiguous two slots [ebp+8]/[ebp+0xC] with ret_imm 8 keep the old
// output: stack_off 0/4, Callee cleanup with ret_imm 8 (anti-regression).
void test_contiguous_slots_unchanged() {
    codegen::AbiFacts facts = base_facts();
    facts.stack_arg_reads = {stack_read(8), stack_read(0xC)};
    facts.normal_returns[0].ret_imm_bytes = 8;

    const abi::GuestAbi abi = expect_success("contiguous ret_imm 8", facts);
    expect_i32_eax_return(abi);
    CHECK(abi.this_unused);
    CHECK(abi.params_count == 2);
    CHECK(abi.params.size() == 2);
    if (abi.params.size() == 2) {
        expect_stack_param(abi.params[0], 0, 0);
        expect_stack_param(abi.params[1], 1, 4);
    }
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(abi.cleanup.ret_imm_bytes == 8);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
}

// 4. Negative cases: the ret_imm must agree with max_read_end - arg0_offset,
// not with the old parameter-count*4 compacted expectation.
void test_ret_imm_cross_check_negative_cases() {
    // Gapped reads [ebp+8]/[ebp+0x10] span 12 bytes (0x14 - 8); the old-style
    // compacted count*4 value 8 must be rejected.
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_arg_reads = {stack_read(8), stack_read(0x10)};
        facts.normal_returns[0].ret_imm_bytes = 8;
        expect_failure("gapped old-style compacted ret_imm 8", facts,
                       "facts_ret_imm_bytes");
    }
    // Gapped reads [ebp+8]/[ebp+0x10] with ret_imm 16 exceed the real
    // 12-byte read span -> rejected.
    {
        codegen::AbiFacts facts = base_facts();
        facts.stack_arg_reads = {stack_read(8), stack_read(0x10)};
        facts.normal_returns[0].ret_imm_bytes = 16;
        expect_failure("gapped ret_imm above max_read_end", facts,
                       "facts_ret_imm_bytes");
    }
}

}  // namespace

int main() {
    test_holes_ret_imm_16_success();
    test_holes_ret_imm_12_rejected();
    test_contiguous_slots_unchanged();
    test_ret_imm_cross_check_negative_cases();

    std::printf("abi stack arg holes probe: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
