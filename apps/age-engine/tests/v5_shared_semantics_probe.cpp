// P5 shared-body negative flags probes.
//
// These are pure build-time probes over the shared validator/dataflow:
//   1. `cmp ecx,ecx; shr eax,1; jl` must be rejected because the shift leaves
//      SF/OF undefined (the shared table only defines CF/ZF for the shift).
//   2. `cmp ecx,ecx; sub esp,8; jl` must be rejected because the structural
//      sub esp,imm marker does not materialize guest flags in the shared CFG
//      body; the prior flags cannot be reused across it.
// Both are synthetic byte fixtures; no AGE asset, old emulator, AOT or .lst is
// used as an oracle.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>

#include "age/contracts/diagnostic.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::codegen::FunctionAnalysis;

constexpr guest_ea kBaseEa = 0x70004000u;

bool expect_rejected(std::span<const u8> code, guest_ea base_ea,
                     guest_ea expected_insn_ea, const char* label) {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool ok =
        age::engine::codegen::analyze_function(code, base_ea, &analysis,
                                               &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s was accepted; "
                     "expected gen.undef_value_use at 0x%08x\n",
                     label, static_cast<unsigned>(expected_insn_ea));
        return false;
    }
    if (diagnostic.code != "gen.undef_value_use" ||
        !diagnostic.insn_ea.has_value() ||
        diagnostic.insn_ea.value() != expected_insn_ea) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s rejected with "
                     "code=%s insn_ea=",
                     label, diagnostic.code.c_str());
        if (diagnostic.insn_ea.has_value()) {
            std::fprintf(stderr, "0x%08x",
                         static_cast<unsigned>(diagnostic.insn_ea.value()));
        } else {
            std::fprintf(stderr, "<none>");
        }
        std::fprintf(stderr, ", expected code=gen.undef_value_use insn_ea=0x%08x\n",
                     static_cast<unsigned>(expected_insn_ea));
        return false;
    }
    std::printf("v5_shared_semantics_probe: %s rejected as expected "
                "(gen.undef_value_use at 0x%08x)\n",
                label, static_cast<unsigned>(expected_insn_ea));
    return true;
}

bool run_shift_case() {
    // 55 8B EC            push ebp; mov ebp,esp
    // 39 C9               cmp ecx,ecx
    // D1 E8               shr eax,1        (masked count 1: SF/OF undefined)
    // 7C 02               jl +2            (reads SF/OF; must be rejected)
    // 5D C3               pop ebp; ret
    // 90 5D C3            target: nop; pop ebp; ret
    constexpr u8 code[] = {
        0x55, 0x8B, 0xEC, 0x39, 0xC9, 0xD1, 0xE8,
        0x7C, 0x02, 0x5D, 0xC3, 0x90, 0x5D, 0xC3,
    };
    return expect_rejected(std::span<const u8>(code, sizeof(code)), kBaseEa,
                           kBaseEa + 0x07u, "shift_then_jl");
}

bool run_subesp_case() {
    // 55 8B EC            push ebp; mov ebp,esp
    // 39 C9               cmp ecx,ecx
    // 83 EC 08            sub esp,8       (structural marker; flags not materialized)
    // 7C 02               jl +2            (must not reuse the cmp flags)
    // 5D C3               pop ebp; ret
    // 90 5D C3            target: nop; pop ebp; ret
    constexpr u8 code[] = {
        0x55, 0x8B, 0xEC, 0x39, 0xC9, 0x83, 0xEC, 0x08,
        0x7C, 0x02, 0x5D, 0xC3, 0x90, 0x5D, 0xC3,
    };
    return expect_rejected(std::span<const u8>(code, sizeof(code)), kBaseEa,
                           kBaseEa + 0x08u, "subesp_then_jl");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr,
                     "usage: age_engine_v5_shared_semantics_probe "
                     "<shift|subesp>\n");
        return 2;
    }
    bool ok = false;
    if (std::strcmp(argv[1], "shift") == 0) {
        ok = run_shift_case();
    } else if (std::strcmp(argv[1], "subesp") == 0) {
        ok = run_subesp_case();
    } else {
        std::fprintf(stderr,
                     "age_engine_v5_shared_semantics_probe: unknown case '%s'\n",
                     argv[1]);
        return 2;
    }
    return ok ? 0 : 1;
}
