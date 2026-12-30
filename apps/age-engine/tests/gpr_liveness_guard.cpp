// Synthetic unit tests for block-level GPR live_in dataflow analysis.
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <vector>

#include "abi/gpr_liveness.h"
#include "analysis/decode.h"
#include "analysis/ir.h"

namespace {

using age::engine::u8;
using age::engine::guest_ea;
using age::engine::abi::GprBlockSummary;
using age::engine::abi::GprRW;
using age::engine::abi::compute_entry_live_in;
using age::engine::abi::gpr_rw_of;
using age::engine::abi::summarize_block_gpr;
using age::engine::codegen::DecodedInsn;
using age::engine::codegen::Gpr32;
using age::engine::codegen::decode_instruction;

constexpr std::uint8_t bit(Gpr32 gpr) noexcept {
    return static_cast<std::uint8_t>(1u << static_cast<unsigned>(gpr));
}

int g_failures = 0;

void check(bool cond, const char* label) {
    if (cond) return;
    ++g_failures;
    std::printf("FAIL %s\n", label);
}

DecodedInsn decode_one(std::initializer_list<unsigned> raw, guest_ea ea = 0x00401000u) {
    std::vector<u8> bytes;
    bytes.reserve(raw.size());
    for (const unsigned b : raw) bytes.push_back(static_cast<u8>(b));
    const auto res = decode_instruction(bytes, ea);
    check(res.ok(), "decode_one succeeded");
    return *res.insn;
}

void test_read_before_write_in_live_in() {
    // mov eax, eax; add ecx, esi; mov edi, [edi]
    // All four (eax, ecx, esi, edi) are read before any full 32-bit write.
    std::vector<DecodedInsn> insns = {
        decode_one({0x89, 0xC0}),        // mov eax, eax
        decode_one({0x01, 0xF1}),        // add ecx, esi
        decode_one({0x8B, 0x3F}),        // mov edi, [edi]
        decode_one({0xB8, 1, 0, 0, 0}),  // mov eax, 1 (after read: still live-in)
    };
    GprBlockSummary b = summarize_block_gpr(insns);
    const std::uint8_t live_in = compute_entry_live_in(std::span(&b, 1), 0);
    const std::uint8_t expected =
        bit(Gpr32::Eax) | bit(Gpr32::Ecx) | bit(Gpr32::Esi) | bit(Gpr32::Edi);
    check((live_in & expected) == expected, "read-before-write eax/ecx/esi/edi in live_in");
}

void test_self_zeroing_xor_and_sub() {
    // xor eax, eax  -> pure write, no read
    const DecodedInsn xor_eax = decode_one({0x31, 0xC0});
    const GprRW rw_xor = gpr_rw_of(xor_eax);
    check(rw_xor.read == 0 && rw_xor.write == bit(Gpr32::Eax),
          "xor eax, eax is pure write");

    // sub ecx, ecx  -> pure write, no read
    const DecodedInsn sub_ecx = decode_one({0x29, 0xC9});
    const GprRW rw_sub = gpr_rw_of(sub_ecx);
    check(rw_sub.read == 0 && rw_sub.write == bit(Gpr32::Ecx),
          "sub ecx, ecx is pure write");

    // Using them before any read keeps them out of entry live_in.
    std::vector<DecodedInsn> insns = {
        xor_eax,
        sub_ecx,
        decode_one({0x01, 0xC8}),  // add eax, ecx
    };
    GprBlockSummary b = summarize_block_gpr(insns);
    const std::uint8_t live_in = compute_entry_live_in(std::span(&b, 1), 0);
    check(live_in == 0, "self-zeroed eax/ecx not in live_in");
}

void test_partial_write_conservative_read() {
    // mov al, 1  (B0 01): 8-bit partial write preserves upper bits -> read EAX, no kill.
    const DecodedInsn mov_al = decode_one({0xB0, 0x01});
    const GprRW rw_al = gpr_rw_of(mov_al);
    check((rw_al.read & bit(Gpr32::Eax)) != 0 && (rw_al.write & bit(Gpr32::Eax)) == 0,
          "mov al, imm8 conservatively reads eax and does not kill");

    // mov ax, 1  (66 B8 01 00): 16-bit partial write -> read EAX, no kill.
    const DecodedInsn mov_ax = decode_one({0x66, 0xB8, 0x01, 0x00});
    const GprRW rw_ax = gpr_rw_of(mov_ax);
    check((rw_ax.read & bit(Gpr32::Eax)) != 0 && (rw_ax.write & bit(Gpr32::Eax)) == 0,
          "mov ax, imm16 conservatively reads eax and does not kill");

    std::vector<DecodedInsn> insns = {mov_al};
    GprBlockSummary b = summarize_block_gpr(insns);
    const std::uint8_t live_in = compute_entry_live_in(std::span(&b, 1), 0);
    check((live_in & bit(Gpr32::Eax)) != 0, "mov al, 1 puts eax in entry live_in");
}

void test_cfg_branch_join_fixed_point() {
    // B0: xor eax, eax; branch -> B1, B2
    // B1: mov edx, ecx        (use ecx, def edx) -> B3
    // B2: mov eax, esi        (use esi, def eax) -> B3
    // B3: add eax, edi        (use eax, edi, def eax)
    //
    // Expected entry live_in(B0):
    //   - ecx (from B1)
    //   - esi (from B2)
    //   - edi (from B3, through B1/B2)
    //   - NOT eax (killed by B0's xor eax, eax)
    GprBlockSummary b0 = summarize_block_gpr(std::vector<DecodedInsn>{
        decode_one({0x31, 0xC0}),  // xor eax, eax
    });
    b0.succs = {1, 2};

    GprBlockSummary b1 = summarize_block_gpr(std::vector<DecodedInsn>{
        decode_one({0x89, 0xCA}),  // mov edx, ecx
    });
    b1.succs = {3};

    GprBlockSummary b2 = summarize_block_gpr(std::vector<DecodedInsn>{
        decode_one({0x89, 0xF0}),  // mov eax, esi
    });
    b2.succs = {3};

    GprBlockSummary b3 = summarize_block_gpr(std::vector<DecodedInsn>{
        decode_one({0x01, 0xF8}),  // add eax, edi
    });
    b3.succs = {};

    const std::vector<GprBlockSummary> cfg = {b0, b1, b2, b3};
    const std::uint8_t live_in = compute_entry_live_in(cfg, 0);
    const std::uint8_t expected =
        bit(Gpr32::Ecx) | bit(Gpr32::Esi) | bit(Gpr32::Edi);
    check(live_in == expected, "branch/join CFG fixed-point entry live_in");
}

}  // namespace

int main() {
    test_read_before_write_in_live_in();
    test_self_zeroing_xor_and_sub();
    test_partial_write_conservative_read();
    test_cfg_branch_join_fixed_point();
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS gpr_liveness_guard\n");
    return 0;
}
