// P5 shared-body negative flags probes (R2 S1b migration).
//
// These are pure build-time probes over the shared validator/dataflow plus the
// shared generation-validation entry:
//   1. `cmp ecx,ecx; shr eax,1; jl` leaves SF/OF undefined after the shift; the
//      shared analyzer now accepts the function and records the missing flags
//      facts, and the generation check rejects the jl (FlagsReadBeforeWrite).
//   2. `cmp ecx,ecx; sub esp,8; jl` does not reuse the cmp flags across the
//      structural sub esp,imm marker; the analyzer records the jl's missing
//      flags and the generation check rejects it.
// Both are synthetic byte fixtures; no AGE asset, old emulator, AOT or .lst is
// used as an oracle.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>

#include "age/contracts/diagnostic.h"
#include "codegen/generation_validation.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationFailureKind;
using age::engine::codegen::GenerationValidationInputs;

constexpr guest_ea kBaseEa = 0x70004000u;

bool expect_rejected(std::span<const u8> code, guest_ea base_ea,
                     guest_ea expected_insn_ea, const char* label) {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool ok =
        age::engine::codegen::analyze_function(code, base_ea, &analysis,
                                               &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s analysis was "
                     "rejected (code=%s); expected analysis success with "
                     "missing flags facts at 0x%08x\n",
                     label, diagnostic.code.c_str(),
                     static_cast<unsigned>(expected_insn_ea));
        return false;
    }
    bool found_insn = false;
    bool missing_flags = false;
    for (const auto& fact : analysis.facts.insn_definedness) {
        if (fact.ea == expected_insn_ea) {
            found_insn = true;
            missing_flags = fact.flags_missing != 0;
            break;
        }
    }
    if (!found_insn || !missing_flags) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s missing flags facts "
                     "at 0x%08x (found=%d missing=%d)\n",
                     label, static_cast<unsigned>(expected_insn_ea),
                     found_insn ? 1 : 0, missing_flags ? 1 : 0);
        return false;
    }

    GenerationValidationInputs inputs;
    // Only the flags/local/post-restore facts are under test here; this
    // fixture also reads ECX/EAX before writing them.
    inputs.enforce_gpr_definedness = false;
    GenerationValidationFailure failure;
    if (age::engine::codegen::validate_generation_inputs(analysis, inputs,
                                                         &failure)) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s generation "
                     "validation accepted; expected FlagsReadBeforeWrite at "
                     "0x%08x\n",
                     label, static_cast<unsigned>(expected_insn_ea));
        return false;
    }
    if (failure.kind !=
            GenerationValidationFailureKind::FlagsReadBeforeWrite ||
        failure.insn_ea != expected_insn_ea) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s validation kind=%d "
                     "insn_ea=0x%08x, expected FlagsReadBeforeWrite at "
                     "0x%08x\n",
                     label, static_cast<int>(failure.kind),
                     static_cast<unsigned>(failure.insn_ea),
                     static_cast<unsigned>(expected_insn_ea));
        return false;
    }
    const Diagnostic mapped =
        age::engine::codegen::make_generation_validation_diagnostic(analysis,
                                                                    failure);
    if (mapped.code != "gen.undef_value_use" || mapped.phase != "emit" ||
        !mapped.insn_ea.has_value() ||
        mapped.insn_ea.value() != expected_insn_ea) {
        std::fprintf(stderr,
                     "FAIL v5_shared_semantics_probe: %s mapped diagnostic "
                     "code=%s phase=%s insn_ea=",
                     label, mapped.code.c_str(), mapped.phase.c_str());
        if (mapped.insn_ea.has_value()) {
            std::fprintf(stderr, "0x%08x",
                         static_cast<unsigned>(mapped.insn_ea.value()));
        } else {
            std::fprintf(stderr, "<none>");
        }
        std::fprintf(stderr,
                     ", expected code=gen.undef_value_use phase=emit "
                     "insn_ea=0x%08x\n",
                     static_cast<unsigned>(expected_insn_ea));
        return false;
    }
    std::printf("v5_shared_semantics_probe: %s analysis succeeded with missing "
                "flags facts; generation validation rejected "
                "(gen.undef_value_use at 0x%08x)\n",
                label, static_cast<unsigned>(expected_insn_ea));
    return true;
}

bool run_shift_case() {
    // 55 8B EC            push ebp; mov ebp,esp
    // 39 C9               cmp ecx,ecx
    // D1 E8               shr eax,1        (masked count 1: SF/OF undefined)
    // 7C 02               jl +2            (reads SF/OF; missing flags fact)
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
    // 7C 02               jl +2            (reads SF/OF; missing flags fact)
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
