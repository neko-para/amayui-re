// Module 03 S2a-1 probe: direct-call analysis/IR/dataflow facts (no codegen).
//
// Synthetic byte fixtures only. Expected values come from the x86 encodings
// and the S2a design (Op::Call -> CallDirect cluster with PushCallArg and
// AddEspImm; CallDirect's fixed I32/EAX return assumption). No AGE asset, old
// emulator, AOT or .lst is used as an oracle.
#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/abi_facts.h"
#include "codegen/decode.h"
#include "codegen/generation_validation.h"
#include "codegen/ir.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationFailureKind;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::Gpr32;
using age::engine::codegen::InsnRole;
using age::engine::codegen::Operand;
using age::engine::codegen::OperandKind;
using age::engine::codegen::Op;
using age::engine::codegen::StructuralKind;
using age::engine::codegen::ValidatedInsn;
using age::engine::codegen::kFlagCf;
using age::engine::codegen::kFlagOf;
using age::engine::codegen::kFlagSf;
using age::engine::codegen::kFlagZf;

constexpr age::engine::codegen::FlagsMask kTrackedFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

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

bool analyze_bytes(std::initializer_list<u8> bytes, guest_ea ea,
                   FunctionAnalysis* analysis, Diagnostic* diagnostic) {
    return age::engine::codegen::analyze_function(code_of(bytes), ea, analysis,
                                                  diagnostic);
}

std::optional<ValidatedInsn> decode_validate(std::initializer_list<u8> bytes,
                                             guest_ea ea, Diagnostic* diagnostic) {
    const auto decoded = age::engine::codegen::decode_instruction(code_of(bytes), ea);
    if (!decoded.ok()) {
        return std::nullopt;
    }
    ValidatedInsn validated;
    if (!age::engine::codegen::validate_instruction(*decoded.insn, &validated,
                                                    diagnostic)) {
        return std::nullopt;
    }
    return validated;
}

void expect_severity(const Diagnostic& diagnostic, const char* label) {
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.form.has_value());
    CHECK(!diagnostic.form.has_value() || !diagnostic.form->empty());
    if (diagnostic.phase != "analyze" || diagnostic.severity != "error") {
        std::fprintf(stderr, "FAIL %s: phase=%s severity=%s\n", label,
                     diagnostic.phase.c_str(), diagnostic.severity.c_str());
    }
}

bool expect_analysis_failure(std::initializer_list<u8> bytes, guest_ea ea,
                             const char* expected_code,
                             guest_ea expected_insn_ea, const char* label) {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    if (analyze_bytes(bytes, ea, &analysis, &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analysis was accepted; expected %s at 0x%08x\n",
                     label, expected_code, static_cast<unsigned>(expected_insn_ea));
        ++g_failures;
        return false;
    }
    if (diagnostic.code != expected_code || !diagnostic.insn_ea.has_value() ||
        diagnostic.insn_ea.value() != expected_insn_ea) {
        std::fprintf(stderr,
                     "FAIL %s: code=%s insn_ea=", label,
                     diagnostic.code.c_str());
        if (diagnostic.insn_ea.has_value()) {
            std::fprintf(stderr, "0x%08x",
                         static_cast<unsigned>(diagnostic.insn_ea.value()));
        } else {
            std::fprintf(stderr, "<none>");
        }
        std::fprintf(stderr, ", expected code=%s insn_ea=0x%08x (reason=%s)\n",
                     expected_code, static_cast<unsigned>(expected_insn_ea),
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    expect_severity(diagnostic, label);
    return true;
}

bool expect_validate_failure(std::initializer_list<u8> bytes, guest_ea ea,
                             const char* expected_code, const char* label) {
    const auto decoded =
        age::engine::codegen::decode_instruction(code_of(bytes), ea);
    if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL %s: fixture failed to decode\n", label);
        ++g_failures;
        return false;
    }
    ValidatedInsn validated;
    Diagnostic diagnostic;
    if (age::engine::codegen::validate_instruction(*decoded.insn, &validated,
                                                   &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: validate_instruction accepted; expected %s\n",
                     label, expected_code);
        ++g_failures;
        return false;
    }
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr, "FAIL %s: code=%s expected=%s (reason=%s)\n",
                     label, diagnostic.code.c_str(), expected_code,
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    expect_severity(diagnostic, label);
    return true;
}

const ValidatedInsn* find_insn(const FunctionAnalysis& analysis, guest_ea ea) {
    for (const ValidatedInsn& validated : analysis.insns) {
        if (validated.insn.ea == ea) {
            return &validated;
        }
    }
    return nullptr;
}

}  // namespace

int main() {
    // --- Positive caller fixture (design S2a caller bytes) ----------------
    // 55 8B EC               push ebp; mov ebp,esp
    // 8B 45 08               mov eax,[ebp+8]
    // 8B 4D 0C               mov ecx,[ebp+0Ch]
    // 51                     push ecx
    // 50                     push eax
    // E8 F0 0F 00 00         call 0x70002000 (call site 0x7000100B)
    // 83 C4 08               add esp,8
    // 5D C3                  pop ebp; ret
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D,
                             0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x0F, 0x00, 0x00,
                             0x83, 0xC4, 0x08, 0x5D, 0xC3},
                            0x70001000u, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        // R2 S2a: canonical exit_writes is explicit non-call writes only;
        // the call's caller-saved clobber contributes definedness to
        // return_defs (must-defined intersection) but never to exit_writes.
        CHECK(analysis.facts.exit_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX));
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.ea == 0x7000100Bu);
            CHECK(site.target_ea == 0x70002000u);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].source_ea == 0x7000100Au);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].width_bits == 32);
                CHECK(site.args[1].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[1].gpr == Gpr32::Ecx);
                CHECK(site.args[1].source_ea == 0x70001009u);
                CHECK(site.args[1].stack_off == 4u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == 0x70001010u);
            CHECK(site.cleanup_bytes == 8u);
            CHECK(site.fallthrough_ea == 0x70001010u);
            CHECK(site.caller_saved_writes ==
                  RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
            CHECK(site.in_eh_funclet == false);
            CHECK(site.return_consumption_analyzed == false);
            CHECK(site.return_consumed.empty());
        }
        CHECK(analysis.facts.flags_undefined == kTrackedFlags);
        CHECK(analysis.facts.flags_read == 0);
        CHECK(analysis.facts.stack_arg_reads.size() == 2);

        const ValidatedInsn* push_ecx = find_insn(analysis, 0x70001009u);
        const ValidatedInsn* push_eax = find_insn(analysis, 0x7000100Au);
        const ValidatedInsn* call_insn = find_insn(analysis, 0x7000100Bu);
        const ValidatedInsn* add_insn = find_insn(analysis, 0x70001010u);
        CHECK(push_ecx != nullptr && push_ecx->structure ==
                                         StructuralKind::PushCallArg);
        CHECK(push_eax != nullptr && push_eax->structure ==
                                         StructuralKind::PushCallArg);
        CHECK(call_insn != nullptr &&
              call_insn->structure == StructuralKind::CallDirect);
        CHECK(call_insn != nullptr &&
              call_insn->insn.op == Op::Call);
        CHECK(call_insn != nullptr &&
              call_insn->flags.undefined == kTrackedFlags);
        CHECK(add_insn != nullptr &&
              add_insn->structure == StructuralKind::AddEspImm);
        CHECK(add_insn != nullptr && add_insn->flags.undefined == kTrackedFlags);
    }

    // --- Positive: a 0-arg call defines EAX (fixed I32/EAX assumption) -----
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            0x70003000u, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        // Call-only canonical view: no explicit non-call writes; the
        // caller-saved clobber defines EAX/ECX/EDX on every return.
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.ea == 0x70003003u);
            CHECK(site.target_ea == 0x70003008u);
            CHECK(site.args.empty());
            CHECK(!site.has_cleanup);
            CHECK(site.cleanup_ea == 0);
            CHECK(site.caller_saved_writes ==
                  RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        }
        CHECK(analysis.facts.flags_undefined == kTrackedFlags);
    }

    // --- Positive: push imm8 (0x6A, sign-extended) and push imm32 ----------
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x07, 0x68, 0x03, 0x00,
                             0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x83,
                             0xC4, 0x08, 0x5D, 0xC3},
                            0x70005000u, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.ea == 0x7000500Au);
            CHECK(site.target_ea == 0x7000500Fu);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 3u);
                CHECK(site.args[0].source_ea == 0x70005005u);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 7u);
                CHECK(site.args[1].source_ea == 0x70005003u);
                CHECK(site.args[1].stack_off == 4u);
            }
            CHECK(site.has_cleanup && site.cleanup_bytes == 8u);
            CHECK(site.cleanup_ea == 0x7000500Fu);
        }
    }

    // --- Positive: push ebx is a callee-saved save, not a call argument ----
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0xE8, 0x00, 0x00, 0x00,
                             0x00, 0x5B, 0x5D, 0xC3},
                            0x70006000u, &analysis, &diagnostic));
        CHECK(analysis.facts.saved_restored.size() == 1);
        if (analysis.facts.saved_restored.size() == 1) {
            CHECK(analysis.facts.saved_restored[0].reg == Reg::EBX);
            CHECK(analysis.facts.saved_restored[0].save_ea == 0x70006003u);
            CHECK(analysis.facts.saved_restored[0].restore_eas.size() == 1);
            if (analysis.facts.saved_restored[0].restore_eas.size() == 1) {
                CHECK(analysis.facts.saved_restored[0].restore_eas[0] ==
                      0x70006009u);
            }
        }
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.ea == 0x70006004u);
            CHECK(site.target_ea == 0x70006009u);
            CHECK(site.args.empty());
            CHECK(!site.has_cleanup);
            CHECK(site.cleanup_ea == 0);
        }
    }

    // --- Positive: push reads an undefined GPR -> entry_live_in -----------
    // Same as the caller fixture minus `mov ecx,[ebp+0Ch]`; ECX is read by
    // `push ecx` before any definition and must appear in entry_live_in.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x51, 0x50,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x08,
                             0x5D, 0xC3},
                            0x7000B000u, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(analysis.facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.ea == 0x7000B008u);
            CHECK(site.target_ea == 0x7000B00Du);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[1].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[1].gpr == Gpr32::Ecx);
            }
            CHECK(site.has_cleanup && site.cleanup_bytes == 8u);
            CHECK(site.cleanup_ea == 0x7000B00Du);
        }
    }

    // --- Positive: multiple calls with their own cleanup -------------------
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xE8, 0x10, 0x00, 0x00, 0x00,
                             0x83, 0xC4, 0x08, 0xE8, 0x10, 0x00, 0x00, 0x00,
                             0x83, 0xC4, 0x04, 0x5D, 0xC3},
                            0x7000C000u, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(analysis.facts.call_sites.size() == 2);
        if (analysis.facts.call_sites.size() == 2) {
            const CallSiteFact& first = analysis.facts.call_sites[0];
            const CallSiteFact& second = analysis.facts.call_sites[1];
            CHECK(first.kind == CallTargetKind::Direct);
            CHECK(first.ea == 0x7000C003u);
            CHECK(first.target_ea == 0x7000C018u);
            CHECK(first.has_cleanup && first.cleanup_bytes == 8u);
            CHECK(first.cleanup_ea == 0x7000C008u);
            CHECK(first.fallthrough_ea == 0x7000C008u);
            CHECK(second.kind == CallTargetKind::Direct);
            CHECK(second.ea == 0x7000C00Bu);
            CHECK(second.target_ea == 0x7000C020u);
            CHECK(second.has_cleanup && second.cleanup_bytes == 4u);
            CHECK(second.cleanup_ea == 0x7000C010u);
            CHECK(second.fallthrough_ea == 0x7000C010u);
        }
    }

    // --- validate_instruction: new structural forms and flag disclosure -----
    {
        Diagnostic diagnostic;
        const std::optional<ValidatedInsn> call =
            decode_validate({0xE8, 0x00, 0x00, 0x00, 0x00}, 0x7000D000u,
                            &diagnostic);
        CHECK(call.has_value());
        if (call.has_value()) {
            CHECK(call->insn.op == Op::Call);
            CHECK(call->structure == StructuralKind::CallDirect);
            CHECK(call->flags.undefined == kTrackedFlags);
        }
        const std::optional<ValidatedInsn> push_reg =
            decode_validate({0x51}, 0x7000D000u, &diagnostic);
        CHECK(push_reg.has_value());
        if (push_reg.has_value()) {
            CHECK(push_reg->insn.op == Op::Push);
            CHECK(push_reg->structure == StructuralKind::PushCallArg);
            bool read_ecx = false;
            for (const auto& effect : push_reg->regs) {
                if (effect.gpr == Gpr32::Ecx && effect.width_bits == 32 &&
                    effect.read && !effect.write) {
                    read_ecx = true;
                }
            }
            CHECK(read_ecx);
        }
        const std::optional<ValidatedInsn> push_imm =
            decode_validate({0x68, 0x34, 0x12, 0x00, 0x00}, 0x7000D000u,
                            &diagnostic);
        CHECK(push_imm.has_value());
        if (push_imm.has_value()) {
            CHECK(push_imm->insn.op == Op::Push);
            CHECK(push_imm->structure == StructuralKind::PushCallArg);
            CHECK(push_imm->regs.empty());
        }
        const std::optional<ValidatedInsn> add_esp =
            decode_validate({0x83, 0xC4, 0x08}, 0x7000D000u, &diagnostic);
        CHECK(add_esp.has_value());
        if (add_esp.has_value()) {
            CHECK(add_esp->insn.op == Op::Add);
            CHECK(add_esp->structure == StructuralKind::AddEspImm);
            CHECK(add_esp->flags.undefined == kTrackedFlags);
        }
    }
    // R2 S2a: opaque register/memory calls are in the union table; the generic
    // resolver rejects them as NoUsableCallPlan (direct_call_codegen_probe
    // covers that).
    {
        Diagnostic diagnostic;
        const std::optional<ValidatedInsn> call_reg = decode_validate(
            {0xFF, 0xD0}, 0x7000D000u, &diagnostic);
        CHECK(call_reg.has_value());
        if (call_reg.has_value()) {
            CHECK(call_reg->insn.op == Op::Call);
            CHECK(call_reg->is_call);
            CHECK(call_reg->call_kind == CallTargetKind::Register);
            CHECK(call_reg->call_target_reg == Gpr32::Eax);
            CHECK(call_reg->structure == StructuralKind::None);
            CHECK(call_reg->flags.undefined == kTrackedFlags);
        }
        const std::optional<ValidatedInsn> call_mem = decode_validate(
            {0xFF, 0x10}, 0x7000D000u, &diagnostic);
        CHECK(call_mem.has_value());
        if (call_mem.has_value()) {
            CHECK(call_mem->is_call);
            CHECK(call_mem->call_kind == CallTargetKind::Memory);
            CHECK(call_mem->call_target_mem.has_value());
            if (call_mem->call_target_mem.has_value()) {
                CHECK(call_mem->call_target_mem->has_base);
                CHECK(call_mem->call_target_mem->base == Gpr32::Eax);
                CHECK(call_mem->call_target_mem->disp == 0);
            }
        }
    }
    expect_validate_failure({0x9A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
                            0x7000D000u, "gen.form_unsupported", "call far");
    {
        Diagnostic diagnostic;
        const std::optional<ValidatedInsn> push_mem =
            decode_validate({0xFF, 0x75, 0x08}, 0x7000D000u, &diagnostic);
        CHECK(push_mem.has_value());
        if (push_mem.has_value()) {
            CHECK(push_mem->insn.op == Op::Push);
            CHECK(push_mem->is_push);
            CHECK(!push_mem->push_imm);
            CHECK(!push_mem->push_reg);
            CHECK(push_mem->mem.has_value());
            if (push_mem->mem.has_value()) {
                CHECK(push_mem->mem->kind ==
                      age::engine::codegen::ValidatedMemKind::StackArg);
                CHECK(push_mem->mem->width_bits == 32);
                CHECK(push_mem->mem->has_base);
                CHECK(push_mem->mem->base == Gpr32::Ebp);
                CHECK(!push_mem->mem->has_index);
                CHECK(push_mem->mem->disp == 8);
                CHECK(push_mem->mem->read);
                CHECK(!push_mem->mem->write);
            }
        }
    }
    expect_validate_failure({0xFF, 0x33}, 0x7000D000u,
                            "gen.form_unsupported", "push [ebx]");
    expect_validate_failure({0xFF, 0x35, 0x78, 0x56, 0x34, 0x12},
                            0x7000D000u, "gen.form_unsupported",
                            "push [abs]");
    expect_validate_failure({0xFF, 0x75, 0xFC}, 0x7000D000u,
                            "gen.form_unsupported", "push [ebp-4]");
    expect_validate_failure({0xFF, 0x74, 0x8D, 0x08}, 0x7000D000u,
                            "gen.form_unsupported", "push [ebp+ecx*4+8]");
    expect_validate_failure({0xFF, 0x74, 0x24, 0x04}, 0x7000D000u,
                            "gen.esp_unsupported", "push [esp+4]");
    expect_validate_failure({0x66, 0xFF, 0x75, 0x08}, 0x7000D000u,
                            "gen.form_unsupported", "16-bit push [ebp+8]");
    expect_validate_failure({0x54}, 0x7000D000u, "gen.esp_unsupported",
                            "push esp");
    expect_validate_failure({0x01, 0xC4}, 0x7000D000u, "gen.esp_unsupported",
                            "add esp,eax");

    // --- Negatives at analyze_function level ------------------------------
    // R2 S2a: opaque register/memory calls are accepted by the unified
    // analyzer and recorded as call_sites (not Direct); the call-plan resolver
    // rejects them as NoUsableCallPlan at the call EA.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3},
                            0x70007000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == 0x70007003u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.target_reg == Reg::EAX);
            CHECK(site.caller_saved_writes ==
                  RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        }
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    }
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xFF, 0x10, 0x5D, 0xC3},
                            0x70007000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Memory);
            CHECK(site.target_has_base);
            CHECK(site.target_base == Reg::EAX);
            CHECK(site.target_disp == 0);
            CHECK(site.target_has_index == false);
        }
        // [eax] is read by the memory target, so EAX is entry live-in.
        CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::EAX));
    }
    expect_analysis_failure(
        {0x55, 0x8B, 0xEC, 0x9A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
        0x70007000u, "gen.form_unsupported", 0x70007003u, "call far");
    // push [ebp+disp] is an adjacent call argument: CallArgFact::StackArg and a
    // StackArgRead dataflow fact must both be recorded.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x83, 0xC4, 0x04, 0x5D, 0xC3},
                            0x70007000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == 0x70007006u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == 0x7000700Bu);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::StackArg);
                CHECK(site.args[0].stack_disp == 8);
                CHECK(site.args[0].source_ea == 0x70007003u);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].width_bits == 32);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_bytes == 4u);
            CHECK(site.cleanup_ea == 0x7000700Bu);
            CHECK(site.fallthrough_ea == 0x7000700Bu);
        }
        CHECK(analysis.facts.stack_arg_reads.size() == 1);
        if (analysis.facts.stack_arg_reads.size() == 1) {
            const auto& read = analysis.facts.stack_arg_reads[0];
            CHECK(read.ebp_relative);
            CHECK(read.ebp_disp == 8u);
            CHECK(read.width_bits == 32);
            CHECK(!read.written_before_read);
        }
        const ValidatedInsn* push = find_insn(analysis, 0x70007003u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        CHECK(push != nullptr && push->is_push);
        CHECK(push != nullptr && push->mem.has_value() &&
              push->mem->kind ==
                  age::engine::codegen::ValidatedMemKind::StackArg);
    }
    // A body push [ebp+8] outside any call cluster is still accepted by the
    // analyzer and marked PushCallArg (P6 rejects it as unclaimed).
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0x5D, 0xC3},
                            0x70007100u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.empty());
        CHECK(analysis.facts.stack_arg_reads.size() == 1);
        const ValidatedInsn* push = find_insn(analysis, 0x70007103u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
    }
    expect_analysis_failure({0x55, 0x8B, 0xEC, 0x54, 0x5D, 0xC3},
                            0x70007000u, "gen.esp_unsupported", 0x70007003u,
                            "push esp");
    // R2 S2a: a push outside any call cluster is accepted as a body push
    // fact; it is not an argument of any call site.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x5D, 0xC3},
                            0x70007000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.empty());
        CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::EAX));
        const ValidatedInsn* push = find_insn(analysis, 0x70007003u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
    }
    // add esp,imm outside any call cluster is a body stack adjustment.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x83, 0xC4, 0x08, 0x5D, 0xC3},
                            0x70007000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.empty());
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        const ValidatedInsn* add = find_insn(analysis, 0x70007003u);
        CHECK(add != nullptr && add->structure == StructuralKind::None);
        CHECK(add != nullptr && add->role == InsnRole::Structural);
        CHECK(add != nullptr && add->flags.undefined == kTrackedFlags);
    }
    // An argument push separated from the call by another instruction is not
    // in the call's adjacent cluster.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0x50, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xE8, 0x00,
             0x00, 0x00, 0x00, 0x5D, 0xC3},
            0x70008000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            CHECK(analysis.facts.call_sites[0].ea == 0x70008009u);
            CHECK(analysis.facts.call_sites[0].args.empty());
            CHECK(!analysis.facts.call_sites[0].has_cleanup);
        }
        const ValidatedInsn* push = find_insn(analysis, 0x70008003u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
    }
    // An argument push in a different basic block from the call is not part
    // of that call's cluster.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0x39, 0xC9, 0x50, 0x74, 0x00, 0xE8, 0x00, 0x00,
             0x00, 0x00, 0x5D, 0xC3},
            0x70009000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            CHECK(analysis.facts.call_sites[0].ea == 0x70009008u);
            CHECK(analysis.facts.call_sites[0].args.empty());
        }
    }
    // The cleanup add esp must immediately follow the call; a separated
    // add esp is a body stack adjustment.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x90, 0x83, 0xC4,
             0x08, 0x5D, 0xC3},
            0x7000A000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            CHECK(analysis.facts.call_sites[0].ea == 0x7000A003u);
            CHECK(!analysis.facts.call_sites[0].has_cleanup);
            CHECK(analysis.facts.call_sites[0].cleanup_ea == 0);
        }
        const ValidatedInsn* add = find_insn(analysis, 0x7000A009u);
        CHECK(add != nullptr && add->structure == StructuralKind::None);
    }
    // Only the first immediately-following add esp is cleanup; a second
    // add esp is a body stack adjustment.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x08,
             0x83, 0xC4, 0x08, 0x5D, 0xC3},
            0x7000A000u, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == 0x7000A003u);
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == 0x7000A008u);
            CHECK(site.cleanup_bytes == 8u);
        }
        const ValidatedInsn* second_add = find_insn(analysis, 0x7000A00Bu);
        CHECK(second_add != nullptr &&
              second_add->structure == StructuralKind::None);
    }
    // A call clears the tracked flags: a jz right after the call must not
    // reuse the cmp flags. R2 S1b: analysis now succeeds and records the
    // missing flags fact at the jz; the shared generation validation rejects
    // it. jz +0 keeps both successors on the well-formed pop ebp; ret path.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x39, 0xC9, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x74, 0x00, 0x5D, 0xC3},
                            0x7000A000u, &analysis, &diagnostic));
        bool flags_missing_at_jz = false;
        for (const auto& fact : analysis.facts.insn_definedness) {
            if (fact.ea == 0x7000A00Au) {
                flags_missing_at_jz = (fact.flags_missing & kFlagZf) != 0;
            }
        }
        CHECK(flags_missing_at_jz);
        GenerationValidationInputs inputs;
        inputs.enforce_gpr_definedness = false;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == 0x7000A00Au);
        const Diagnostic mapped =
            age::engine::codegen::make_generation_validation_diagnostic(
                analysis, failure);
        CHECK(mapped.code == "gen.undef_value_use");
        CHECK(mapped.insn_ea.has_value() &&
              mapped.insn_ea.value() == 0x7000A00Au);
    }
    // A direct call outside the standard EBP frame body is rejected.
    expect_analysis_failure({0x55, 0x8B, 0xEC, 0x5D, 0xE8, 0x00, 0x00, 0x00,
                             0x00, 0xC3},
                            0x7000A000u, "gen.form_unsupported", 0x7000A004u,
                            "call after pop ebp");
    // A push-argument read of an undefined GPR is a live-in, not an error.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0xE8, 0x00, 0x00, 0x00,
                             0x00, 0x83, 0xC4, 0x04, 0x5D, 0xC3},
                            0x7000B000u, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::EAX));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.ea == 0x7000B004u);
            CHECK(site.target_ea == 0x7000B009u);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].source_ea == 0x7000B003u);
                CHECK(site.args[0].stack_off == 0u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_bytes == 4u);
            CHECK(site.cleanup_ea == 0x7000B009u);
            CHECK(site.fallthrough_ea == 0x7000B009u);
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "direct_call_facts_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "direct_call_facts_probe: OK (%d checks; direct call facts, args "
        "order, cleanup, EAX assumption, flags clearing, negatives)\n",
        g_checks);
    return 0;
}
