// Module 03 R2 S2a unified analyzer probe.
//
// Synthetic byte fixtures only (no AGE asset / .lst / old emulator oracle).
// Covers the S2a contract:
//   - union instruction classifier acceptance/rejection matrix (shared table
//     union the EH-frame facts table; no WinMain-only capability),
//   - one classification payload per CFG instruction and failure atomicity,
//   - standard-EBP single dataflow with explicit non-call exit_writes,
//     must-defined return_defs/return_outputs, call_sites for all call kinds,
//     EBP-relative frame_accesses/lea_facts (fixed + DynamicUnresolved),
//   - standard EBP prologue local seed (push slots; sub esp is not a seed),
//   - CFG join must-defined fixtures for flags/local/GPR (meet uses AND),
//   - body fs:[0] fail-closed in a standard (non-EH) frame,
//   - FunctionAnalysisOptions windows/exclusions normalization.
#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/call_facts.h"
#include "codegen/decode.h"
#include "codegen/frame_access_bridge.h"
#include "codegen/generation_validation.h"
#include "codegen/ir.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::u32;
using age::engine::abi::CodeRange;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::EhFactsExclusion;
using age::engine::codegen::EhFactsExclusionKind;
using age::engine::codegen::FrameAccessFact;
using age::engine::codegen::FrameAccessKind;
using age::engine::codegen::FrameAccessResolution;
using age::engine::codegen::FrameLocalAlias;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionAnalysisOptions;
using age::engine::codegen::FunctionFacts;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationFailureKind;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::Gpr32;
using age::engine::codegen::InsnDefinednessFact;
using age::engine::codegen::LeaFact;
using age::engine::codegen::LocalSlotFact;
using age::engine::codegen::Op;
using age::engine::codegen::ReturnOutputFact;
using age::engine::codegen::ReturnSourceKind;
using age::engine::codegen::StructuralKind;
using age::engine::codegen::ValidatedInsn;
using age::engine::codegen::ValidatedMemKind;
using age::engine::codegen::kFlagCf;
using age::engine::codegen::kFlagOf;
using age::engine::codegen::kFlagSf;
using age::engine::codegen::kFlagZf;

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

std::optional<ValidatedInsn> validate_code(std::initializer_list<u8> bytes,
                                           guest_ea ea, Diagnostic* diagnostic) {
    const auto decoded = age::engine::codegen::decode_instruction(code_of(bytes),
                                                                  ea);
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

bool expect_analyze_failure(std::initializer_list<u8> bytes, guest_ea ea,
                            const char* expected_code,
                            std::optional<guest_ea> expected_insn_ea,
                            const char* expected_form, const char* label) {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    if (analyze_bytes(bytes, ea, &analysis, &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: analysis was accepted; expected %s\n", label,
                     expected_code);
        ++g_failures;
        return false;
    }
    if (diagnostic.code != expected_code ||
        diagnostic.insn_ea != expected_insn_ea ||
        diagnostic.fn_ea != ea) {
        std::fprintf(stderr,
                     "FAIL %s: code=%s fn_ea=%s insn_ea=%s expected code=%s "
                     "insn_ea=%s (reason=%s)\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.fn_ea.has_value() ? "set" : "<none>",
                     diagnostic.insn_ea.has_value() ? "set" : "<none>",
                     expected_code,
                     expected_insn_ea.has_value() ? "set" : "<none>",
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    if (expected_form != nullptr &&
        (!diagnostic.form.has_value() || *diagnostic.form != expected_form)) {
        std::fprintf(stderr, "FAIL %s: form=%s expected=%s\n", label,
                     diagnostic.form.has_value()
                         ? diagnostic.form->c_str()
                         : "<none>",
                     expected_form);
        ++g_failures;
        return false;
    }
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.severity == "error");
    return true;
}

void expect_validate_failure(std::initializer_list<u8> bytes, guest_ea ea,
                             const char* expected_code, const char* label) {
    Diagnostic diagnostic;
    const std::optional<ValidatedInsn> validated =
        validate_code(bytes, ea, &diagnostic);
    if (validated.has_value()) {
        std::fprintf(stderr,
                     "FAIL %s: validate_instruction accepted; expected %s\n",
                     label, expected_code);
        ++g_failures;
        return;
    }
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr, "FAIL %s: code=%s expected=%s (reason=%s)\n",
                     label, diagnostic.code.c_str(), expected_code,
                     diagnostic.reason.c_str());
        ++g_failures;
        return;
    }
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.form.has_value() &&
          diagnostic.form.value() == "gen_instruction");
    CHECK(diagnostic.insn_ea.has_value());
}

const ValidatedInsn* find_insn(const FunctionAnalysis& analysis, guest_ea ea) {
    for (const ValidatedInsn& validated : analysis.insns) {
        if (validated.insn.ea == ea) {
            return &validated;
        }
    }
    return nullptr;
}

const InsnDefinednessFact* find_fact(const FunctionAnalysis& analysis,
                                     guest_ea ea) {
    for (const InsnDefinednessFact& fact : analysis.facts.insn_definedness) {
        if (fact.ea == ea) {
            return &fact;
        }
    }
    return nullptr;
}

bool has_gpr_read_missing(const InsnDefinednessFact* fact, Reg reg,
                          u8 missing_mask) {
    if (fact == nullptr) {
        return false;
    }
    for (const auto& read : fact->gpr_reads) {
        if (read.reg == reg && read.missing_mask == missing_mask) {
            return true;
        }
    }
    return false;
}

bool has_local_read_missing(const InsnDefinednessFact* fact,
                            std::int32_t disp, u8 missing_mask) {
    if (fact == nullptr) {
        return false;
    }
    for (const auto& access : fact->local_accesses) {
        if (access.read && access.ebp_disp == disp &&
            access.missing_mask == missing_mask) {
            return true;
        }
    }
    return false;
}

bool has_reg_effect(const ValidatedInsn* insn, Gpr32 gpr, bool read,
                    bool write) {
    if (insn == nullptr) {
        return false;
    }
    for (const auto& effect : insn->regs) {
        if (effect.gpr == gpr && effect.read == read &&
            effect.write == write) {
            return true;
        }
    }
    return false;
}

// --- union validate matrix -------------------------------------------------
void test_union_validation_matrix() {
    Diagnostic diagnostic;
    const auto accept = [&](std::initializer_list<u8> bytes, const char* label) {
        diagnostic = Diagnostic{};
        const std::optional<ValidatedInsn> v =
            validate_code(bytes, 0x70010000u, &diagnostic);
        ++g_checks;
        if (!v.has_value()) {
            std::fprintf(stderr, "FAIL accept %s: code=%s reason=%s\n", label,
                         diagnostic.code.c_str(), diagnostic.reason.c_str());
            ++g_failures;
        }
        return v;
    };

    // Shared-table value/branch/flag forms.
    accept({0x8B, 0xC1}, "mov r32,r32");
    accept({0xB8, 0x01, 0x00, 0x00, 0x00}, "mov r32,imm");
    accept({0x88, 0xC8}, "mov r8,r8");
    accept({0xB0, 0x05}, "mov r8,imm");
    accept({0x8B, 0x45, 0xFC}, "mov r32,[ebp-4]");
    accept({0x89, 0x45, 0xFC}, "mov [ebp-4],eax");
    accept({0x89, 0x45, 0x08}, "mov [ebp+8],eax");
    accept({0x83, 0xC0, 0x01}, "add eax,1");
    accept({0x83, 0xE8, 0x01}, "sub eax,1");
    accept({0x83, 0xE0, 0x01}, "and eax,1");
    accept({0x83, 0xC8, 0x01}, "or eax,1");
    accept({0x83, 0xF0, 0x01}, "xor eax,1");
    accept({0x83, 0xF8, 0x01}, "cmp eax,1");
    accept({0x85, 0xC0}, "test eax,eax");
    accept({0x83, 0xD8, 0x01}, "sbb eax,1");
    accept({0x40}, "inc eax");
    accept({0xC1, 0xF8, 0x01}, "sar eax,1");
    accept({0xC1, 0xE8, 0x01}, "shr eax,1");
    accept({0x83, 0xC4, 0x08}, "add esp,8");
    accept({0x83, 0xEC, 0x08}, "sub esp,8");
    accept({0x50}, "push eax");
    accept({0x51}, "push ecx");
    accept({0x55}, "push ebp");
    accept({0x6A, 0x07}, "push imm8");
    accept({0x68, 0x03, 0x00, 0x00, 0x00}, "push imm32");
    accept({0x58}, "pop eax");
    accept({0x5B}, "pop ebx");
    accept({0x5D}, "pop ebp");
    accept({0xE8, 0x00, 0x00, 0x00, 0x00}, "call rel32");
    accept({0xEB, 0x00}, "jmp rel8");
    accept({0x74, 0x00}, "jz rel8");
    accept({0x90}, "nop");
    accept({0xC3}, "ret");
    accept({0xC2, 0x08, 0x00}, "ret imm16");

    // Union-only (EH-frame facts) capability.
    const auto mov_mem_sib = accept({0x88, 0x44, 0x8D, 0xF0},
                                    "mov [ebp+ecx*4-0x10],al");
    if (mov_mem_sib.has_value()) {
        CHECK(mov_mem_sib->mem.has_value());
        if (mov_mem_sib->mem.has_value()) {
            CHECK(mov_mem_sib->mem->kind == ValidatedMemKind::FrameIndexed);
            CHECK(mov_mem_sib->mem->has_index);
            CHECK(mov_mem_sib->mem->index == Gpr32::Ecx);
            CHECK(mov_mem_sib->mem->scale == 4);
            CHECK(mov_mem_sib->mem->disp == -0x10);
            CHECK(mov_mem_sib->mem->write);
            CHECK(!mov_mem_sib->mem->read);
        }
    }
    const auto lea = accept({0x8D, 0x45, 0xFC}, "lea eax,[ebp-4]");
    if (lea.has_value()) {
        CHECK(lea->is_lea);
        CHECK(lea->lea_dst == Gpr32::Eax);
        CHECK(lea->mem.has_value());
        if (lea->mem.has_value()) {
            CHECK(lea->mem->is_lea_address);
            CHECK(lea->mem->kind == ValidatedMemKind::StackLocal);
        }
    }
    accept({0x8B, 0x05, 0x78, 0x56, 0x34, 0x12}, "mov eax,[abs]");
    accept({0x89, 0x01}, "mov [ecx],eax");
    accept({0x01, 0x01}, "add [ecx],eax RMW");
    accept({0x01, 0x45, 0xFC}, "add [ebp-4],eax RMW");
    const auto test16 = accept({0x66, 0x85, 0xC0}, "16-bit test ax,ax");
    if (test16.has_value()) {
        CHECK(test16->is_16bit_test);
        CHECK(test16->regs.size() == 2);
        for (const auto& effect : test16->regs) {
            CHECK(effect.width_bits == 16);
            CHECK(effect.byte_offset == 0);
            CHECK(effect.read);
        }
        CHECK(test16->flags.written ==
              (kFlagCf | kFlagZf | kFlagSf | kFlagOf));
    }
    const auto fs_read = accept({0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00},
                                "mov eax,fs:[0]");
    if (fs_read.has_value()) {
        CHECK(fs_read->is_fs0);
        CHECK(fs_read->fs0_read);
        CHECK(!fs_read->fs0_write);
        CHECK(fs_read->fs0_reg == Gpr32::Eax);
        CHECK(fs_read->mem.has_value());
        if (fs_read->mem.has_value()) {
            CHECK(fs_read->mem->kind == ValidatedMemKind::Absolute);
            CHECK(fs_read->mem->segment == age::engine::codegen::SegOverride::Fs);
        }
    }
    const auto fs_write = accept({0x64, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00},
                                 "mov fs:[0],eax");
    if (fs_write.has_value()) {
        CHECK(fs_write->is_fs0);
        CHECK(fs_write->fs0_write);
        CHECK(!fs_write->fs0_read);
    }
    const auto call_reg = accept({0xFF, 0xD0}, "call eax");
    if (call_reg.has_value()) {
        CHECK(call_reg->is_call);
        CHECK(call_reg->call_kind == CallTargetKind::Register);
        CHECK(call_reg->call_target_reg == Gpr32::Eax);
        CHECK(call_reg->flags.undefined ==
              (kFlagCf | kFlagZf | kFlagSf | kFlagOf));
    }
    const auto call_mem = accept({0xFF, 0x10}, "call [eax]");
    if (call_mem.has_value()) {
        CHECK(call_mem->is_call);
        CHECK(call_mem->call_kind == CallTargetKind::Memory);
        CHECK(call_mem->call_target_mem.has_value());
        if (call_mem->call_target_mem.has_value()) {
            CHECK(call_mem->call_target_mem->has_base);
            CHECK(call_mem->call_target_mem->base == Gpr32::Eax);
            CHECK(call_mem->call_target_mem->is_call_target);
        }
    }
    const auto call_ebp = accept({0xFF, 0x55, 0x08}, "call [ebp+8]");
    if (call_ebp.has_value()) {
        CHECK(call_ebp->call_kind == CallTargetKind::Memory);
        CHECK(call_ebp->call_target_mem.has_value());
        if (call_ebp->call_target_mem.has_value()) {
            CHECK(call_ebp->call_target_mem->kind ==
                  ValidatedMemKind::StackArg);
            CHECK(call_ebp->call_target_mem->disp == 8);
        }
    }
    const auto mov_reg_esp = accept({0x8B, 0xC4}, "mov eax,esp");
    if (mov_reg_esp.has_value()) {
        CHECK(mov_reg_esp->is_mov_reg_esp);
    }
    const auto xor_ebp = accept({0x31, 0xE8}, "xor eax,ebp");
    if (xor_ebp.has_value()) {
        CHECK(xor_ebp->is_xor_ebp);
        CHECK(xor_ebp->xor_ebp_reg == Gpr32::Eax);
    }
    const auto mov_ebp_esp = accept({0x8B, 0xEC}, "mov ebp,esp");
    if (mov_ebp_esp.has_value()) {
        CHECK(mov_ebp_esp->is_mov_ebp_esp);
        CHECK(mov_ebp_esp->structure == StructuralKind::SetFrameBase);
    }
    const auto mov_esp_ebp = accept({0x8B, 0xE5}, "mov esp,ebp");
    if (mov_esp_ebp.has_value()) {
        CHECK(mov_esp_ebp->is_mov_esp_ebp);
        CHECK(mov_esp_ebp->structure == StructuralKind::RestoreStack);
    }

    // Rejections (both-not forms and ESP/segment/prefix limits).
    expect_validate_failure({0x0F, 0xB6, 0xC0}, 0x70010000u,
                            "gen.form_unsupported", "movzx");
    expect_validate_failure({0xC1, 0xE0, 0x01}, 0x70010000u,
                            "gen.form_unsupported", "shl");
    expect_validate_failure({0x0F, 0xA4, 0xC8, 0x01}, 0x70010000u,
                            "gen.form_unsupported", "shld");
    expect_validate_failure({0x99}, 0x70010000u, "gen.form_unsupported", "cdq");
    expect_validate_failure({0xF7, 0xF1}, 0x70010000u, "gen.form_unsupported",
                            "div");
    expect_validate_failure({0xF7, 0xD8}, 0x70010000u, "gen.form_unsupported",
                            "neg");
    expect_validate_failure({0xD9, 0x00}, 0x70010000u, "gen.form_unsupported",
                            "fld");
    expect_validate_failure({0xC9}, 0x70010000u, "gen.form_unsupported",
                            "leave");
    expect_validate_failure({0xF3, 0xA4}, 0x70010000u,
                            "gen.form_unsupported", "rep prefix");
    expect_validate_failure({0xF0, 0x01, 0x01}, 0x70010000u,
                            "gen.form_unsupported", "lock prefix");
    expect_validate_failure({0x67, 0x8B, 0x00}, 0x70010000u,
                            "gen.form_unsupported", "address-size prefix");
    expect_validate_failure({0x65, 0x8B, 0x00}, 0x70010000u,
                            "gen.form_unsupported", "gs override");
    expect_validate_failure({0x2E, 0x8B, 0x00}, 0x70010000u,
                            "gen.form_unsupported", "cs override");
    expect_validate_failure({0x8B, 0x04, 0x24}, 0x70010000u,
                            "gen.esp_unsupported", "esp-relative memory");
    expect_validate_failure({0x8B, 0x04, 0x85, 0x78, 0x56, 0x34, 0x12},
                            0x70010000u, "gen.form_unsupported",
                            "absolute+index");
    expect_validate_failure({0x66, 0x89, 0xC0}, 0x70010000u,
                            "gen.form_unsupported", "16-bit mov");
    expect_validate_failure({0x9A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
                            0x70010000u, "gen.form_unsupported", "call far");
    expect_validate_failure({0xFF, 0xE0}, 0x70010000u,
                            "gen.form_unsupported", "indirect jmp");
    expect_validate_failure({0xFF, 0x75, 0x08}, 0x70010000u,
                            "gen.form_unsupported", "push mem");
    expect_validate_failure({0x54}, 0x70010000u, "gen.esp_unsupported",
                            "push esp");
    expect_validate_failure({0x01, 0xC4}, 0x70010000u, "gen.esp_unsupported",
                            "add esp,eax");
    expect_validate_failure({0x8B, 0xE0}, 0x70010000u, "gen.esp_unsupported",
                            "mov esp,eax");
    expect_validate_failure({0x5C}, 0x70010000u, "gen.esp_unsupported",
                            "pop esp");
    expect_validate_failure({0x8B, 0xC5}, 0x70010000u,
                            "gen.form_unsupported", "mov r32,ebp");
    expect_validate_failure({0x89, 0x28}, 0x70010000u,
                            "gen.form_unsupported", "mov [mem],ebp");
}

// --- standard EBP union forms ---------------------------------------------
void test_standard_frame_union_forms() {
    constexpr guest_ea kEa = 0x70020000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x01, 0x8B, 0x15, 0x78,
         0x56, 0x34, 0x12, 0x88, 0x44, 0x8D, 0xF0, 0x8D, 0x45, 0xFC, 0x66,
         0x85, 0xC0, 0xFF, 0xD2, 0xFF, 0x10, 0x01, 0x01, 0x83, 0x45, 0xFC,
         0x01, 0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    CHECK(diagnostic.code.empty());
    CHECK(analysis.insns.size() == analysis.cfg.insns.size());
    for (const auto& cfg_insn : analysis.cfg.insns) {
        CHECK(cfg_insn.effects.has_value());
    }

    const FunctionFacts& facts = analysis.facts;
    // Call sites: register edx then memory [eax], no direct calls.
    CHECK(facts.call_sites.size() == 2);
    if (facts.call_sites.size() == 2) {
        const CallSiteFact& reg = facts.call_sites[0];
        CHECK(reg.ea == kEa + 24u);
        CHECK(reg.kind == CallTargetKind::Register);
        CHECK(reg.target_reg == Reg::EDX);
        CHECK(reg.args.empty());
        CHECK(!reg.has_cleanup);
        CHECK(reg.fallthrough_ea == kEa + 26u);
        CHECK(reg.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        const CallSiteFact& mem = facts.call_sites[1];
        CHECK(mem.ea == kEa + 26u);
        CHECK(mem.kind == CallTargetKind::Memory);
        CHECK(mem.target_has_base);
        CHECK(mem.target_base == Reg::EAX);
        CHECK(mem.target_disp == 0);
        CHECK(mem.fallthrough_ea == kEa + 28u);
        CHECK(mem.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    }
    CHECK(facts.direct_calls.empty());

    // write + RMW memory facts: general [ecx] (+6 write, +28 RMW), absolute
    // read (+8). EBP-relative/indexed accesses are not memory_reads/writes.
    CHECK(facts.memory_writes.size() == 2);
    if (facts.memory_writes.size() == 2) {
        CHECK(facts.memory_writes[0].ea == kEa + 6u);
        CHECK(facts.memory_writes[0].base == Reg::ECX);
        CHECK(facts.memory_writes[0].width_bits == 32);
        CHECK(facts.memory_writes[1].ea == kEa + 28u);
    }
    CHECK(facts.memory_reads.size() == 2);
    if (facts.memory_reads.size() == 2) {
        CHECK(facts.memory_reads[0].ea == kEa + 8u);
        CHECK(facts.memory_reads[0].base == Reg::NONE);
        CHECK(facts.memory_reads[0].disp == 0x12345678u);
        CHECK(facts.memory_reads[1].ea == kEa + 28u);
        CHECK(facts.memory_reads[1].base == Reg::ECX);
    }

    // Frame accesses: stack-arg read, indexed 8-bit write fail-closed, fixed
    // LEA address, fixed local RMW; the EBP+index access is never folded into
    // a fixed slot.
    CHECK(facts.frame_accesses.size() == 4);
    if (facts.frame_accesses.size() == 4) {
        const FrameAccessFact& stack_arg = facts.frame_accesses[0];
        CHECK(stack_arg.source_ea == kEa + 3u);
        CHECK(stack_arg.kind == FrameAccessKind::Read);
        CHECK(stack_arg.disp == 8);
        CHECK(stack_arg.width_bits == 32);
        CHECK(stack_arg.stack_arg);
        CHECK(stack_arg.resolution == FrameAccessResolution::Fixed);
        const FrameAccessFact& indexed = facts.frame_accesses[1];
        CHECK(indexed.source_ea == kEa + 14u);
        CHECK(indexed.kind == FrameAccessKind::Write);
        CHECK(indexed.base == Reg::EBP);
        CHECK(indexed.disp == -0x10);
        CHECK(indexed.has_index);
        CHECK(indexed.index == Reg::ECX);
        CHECK(indexed.scale == 4);
        CHECK(indexed.width_bits == 8);
        CHECK(indexed.resolution == FrameAccessResolution::DynamicUnresolved);
        CHECK(indexed.dynamic_address);
        CHECK(indexed.fail_closed);
        CHECK(!indexed.has_envelope);
        CHECK(!indexed.stack_arg);
        const FrameAccessFact& lea = facts.frame_accesses[2];
        CHECK(lea.source_ea == kEa + 18u);
        CHECK(lea.kind == FrameAccessKind::AddressFormed);
        CHECK(lea.disp == -4);
        CHECK(!lea.has_index);
        CHECK(lea.resolution == FrameAccessResolution::Fixed);
        CHECK(!lea.dynamic_address);
        CHECK(!lea.fail_closed);
        const FrameAccessFact& rmw = facts.frame_accesses[3];
        CHECK(rmw.source_ea == kEa + 30u);
        CHECK(rmw.kind == FrameAccessKind::ReadModifyWrite);
        CHECK(rmw.disp == -4);
        CHECK(rmw.width_bits == 32);
        CHECK(rmw.resolution == FrameAccessResolution::Fixed);
    }

    // LEA facts and aliases.
    CHECK(facts.lea_facts.size() == 1);
    if (facts.lea_facts.size() == 1) {
        const LeaFact& lea = facts.lea_facts[0];
        CHECK(lea.site_ea == kEa + 18u);
        CHECK(lea.dst == Reg::EAX);
        CHECK(lea.has_base);
        CHECK(lea.base == Reg::EBP);
        CHECK(!lea.has_index);
        CHECK(lea.disp == -4);
        CHECK(lea.ebp_relative);
        CHECK(!lea.stack_arg);
        CHECK(lea.ebp_disp == -4);
    }
    CHECK(facts.frame_local_aliases.size() == 1);
    if (facts.frame_local_aliases.size() == 1) {
        const FrameLocalAlias& alias = facts.frame_local_aliases[0];
        CHECK(alias.ebp_disp == -4);
        CHECK(!alias.has_index);
        CHECK(!alias.stack_arg);
        CHECK(alias.lea_eas.size() == 1 &&
              alias.lea_eas[0] == kEa + 18u);
    }

    // Explicit non-call writes only; call clobber contributes to return_defs.
    CHECK(facts.exit_writes == RegSet::of(Reg::EAX).with(Reg::EDX));
    CHECK(facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(facts.prologue_setup_writes.mask() == 0);
    CHECK(facts.segment_accesses.empty());

    // 16-bit test fact at +21 shows only the low 16 bits read (defined by the
    // earlier 32-bit mov), and the 8-bit mov dl,[ebp+0Ch] fact is FrameOther.
    const ValidatedInsn* test16 = find_insn(analysis, kEa + 21u);
    CHECK(test16 != nullptr && test16->is_16bit_test);

    // The indexed write makes the 05 bridge fail closed with the fact in
    // unresolved; the fixed facts still convert into out.
    std::vector<age::engine::threads::FrameAccessFact> out;
    std::vector<FrameAccessFact> unresolved;
    CHECK(!age::engine::codegen::frame_plan_accesses_from_facts(
        facts, &out, &unresolved));
    CHECK(out.size() == 3);
    CHECK(unresolved.size() == 1);
    if (unresolved.size() == 1) {
        CHECK(unresolved[0].source_ea == kEa + 14u);
        CHECK(unresolved[0].has_index);
        CHECK(unresolved[0].index == Reg::ECX);
        CHECK(unresolved[0].resolution ==
              FrameAccessResolution::DynamicUnresolved);
        CHECK(unresolved[0].fail_closed);
    }
}

// --- frame_accesses fixed/FrameOther/LEA + bridge ---------------------------
void test_frame_accesses_and_lea() {
    constexpr guest_ea kEa = 0x70028000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x04, 0x8A, 0x55,
         0x0C, 0x8A, 0x5D, 0xFD, 0x88, 0x44, 0x8D, 0xF0, 0x8D, 0x44, 0x8D,
         0xF0, 0x8D, 0x55, 0x08, 0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.frame_accesses.size() == 7);
    if (facts.frame_accesses.size() == 7) {
        const auto& stack_arg = facts.frame_accesses[0];
        CHECK(stack_arg.source_ea == kEa + 3u);
        CHECK(stack_arg.kind == FrameAccessKind::Read);
        CHECK(stack_arg.disp == 8);
        CHECK(stack_arg.width_bits == 32);
        CHECK(stack_arg.resolution == FrameAccessResolution::Fixed);
        CHECK(stack_arg.stack_arg);
        const auto& frame_other = facts.frame_accesses[1];
        CHECK(frame_other.source_ea == kEa + 6u);
        CHECK(frame_other.kind == FrameAccessKind::Read);
        CHECK(frame_other.disp == 4);
        CHECK(frame_other.width_bits == 32);
        CHECK(!frame_other.stack_arg);
        CHECK(frame_other.resolution == FrameAccessResolution::Fixed);
        const auto& frame_other8 = facts.frame_accesses[2];
        CHECK(frame_other8.source_ea == kEa + 9u);
        CHECK(frame_other8.disp == 12);
        CHECK(frame_other8.width_bits == 8);
        CHECK(!frame_other8.stack_arg);
        const auto& local8 = facts.frame_accesses[3];
        CHECK(local8.source_ea == kEa + 12u);
        CHECK(local8.kind == FrameAccessKind::Read);
        CHECK(local8.disp == -3);
        CHECK(local8.width_bits == 8);
        CHECK(!local8.stack_arg);
        const auto& indexed_write = facts.frame_accesses[4];
        CHECK(indexed_write.source_ea == kEa + 15u);
        CHECK(indexed_write.kind == FrameAccessKind::Write);
        CHECK(indexed_write.has_index);
        CHECK(indexed_write.index == Reg::ECX);
        CHECK(indexed_write.scale == 4);
        CHECK(indexed_write.disp == -0x10);
        CHECK(indexed_write.width_bits == 8);
        CHECK(indexed_write.resolution ==
              FrameAccessResolution::DynamicUnresolved);
        CHECK(indexed_write.dynamic_address);
        CHECK(indexed_write.fail_closed);
        const auto& indexed_lea = facts.frame_accesses[5];
        CHECK(indexed_lea.source_ea == kEa + 19u);
        CHECK(indexed_lea.kind == FrameAccessKind::AddressFormed);
        CHECK(indexed_lea.has_index);
        CHECK(indexed_lea.width_bits == 32);
        CHECK(indexed_lea.resolution ==
              FrameAccessResolution::DynamicUnresolved);
        CHECK(indexed_lea.fail_closed);
        const auto& lea_arg = facts.frame_accesses[6];
        CHECK(lea_arg.source_ea == kEa + 23u);
        CHECK(lea_arg.kind == FrameAccessKind::AddressFormed);
        CHECK(lea_arg.disp == 8);
        CHECK(!lea_arg.has_index);
        CHECK(lea_arg.stack_arg);
        CHECK(lea_arg.resolution == FrameAccessResolution::Fixed);
    }
    CHECK(facts.lea_facts.size() == 2);
    if (facts.lea_facts.size() == 2) {
        CHECK(facts.lea_facts[0].site_ea == kEa + 19u);
        CHECK(facts.lea_facts[0].has_index);
        CHECK(facts.lea_facts[0].index == Reg::ECX);
        CHECK(facts.lea_facts[0].scale == 4);
        CHECK(facts.lea_facts[0].ebp_relative);
        CHECK(facts.lea_facts[0].ebp_disp == -0x10);
        CHECK(!facts.lea_facts[0].stack_arg);
        CHECK(facts.lea_facts[1].site_ea == kEa + 23u);
        CHECK(facts.lea_facts[1].ebp_relative);
        CHECK(facts.lea_facts[1].stack_arg);
        CHECK(facts.lea_facts[1].ebp_disp == 8);
    }
    CHECK(facts.frame_local_aliases.size() == 2);
    if (facts.frame_local_aliases.size() == 2) {
        CHECK(facts.frame_local_aliases[0].has_index);
        CHECK(facts.frame_local_aliases[0].index == Reg::ECX);
        CHECK(facts.frame_local_aliases[0].scale == 4);
        CHECK(!facts.frame_local_aliases[0].stack_arg);
        CHECK(facts.frame_local_aliases[1].ebp_disp == 8);
        CHECK(!facts.frame_local_aliases[1].has_index);
        CHECK(facts.frame_local_aliases[1].stack_arg);
    }
    CHECK(analysis.facts.exit_writes ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX).with(Reg::EBX));
    CHECK(analysis.facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));

    std::vector<age::engine::threads::FrameAccessFact> out;
    std::vector<FrameAccessFact> unresolved;
    CHECK(!age::engine::codegen::frame_plan_accesses_from_facts(
        facts, &out, &unresolved));
    CHECK(out.size() == 5);
    CHECK(unresolved.size() == 2);
    if (unresolved.size() == 2) {
        CHECK(unresolved[0].source_ea == kEa + 15u);
        CHECK(unresolved[0].has_index);
        CHECK(unresolved[0].width_bits == 8);
        CHECK(unresolved[0].fail_closed);
        CHECK(unresolved[1].source_ea == kEa + 19u);
        CHECK(unresolved[1].kind == FrameAccessKind::AddressFormed);
        CHECK(unresolved[1].fail_closed);
    }
}

// --- call_sites args/cleanup/fallthrough for all kinds --------------------
void test_call_sites_all_kinds() {
    constexpr guest_ea kEa = 0x70038000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x6A, 0x07,
         0x51, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x0C, 0xFF,
         0xD1, 0xFF, 0x55, 0x08, 0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.call_sites.size() == 3);
    if (facts.call_sites.size() == 3) {
        const CallSiteFact& direct = facts.call_sites[0];
        CHECK(direct.ea == kEa + 13u);
        CHECK(direct.kind == CallTargetKind::Direct);
        CHECK(direct.target_ea == kEa + 18u);
        CHECK(direct.args.size() == 3);
        if (direct.args.size() == 3) {
            CHECK(direct.args[0].kind == CallArgFact::Kind::Gpr);
            CHECK(direct.args[0].gpr == Gpr32::Eax);
            CHECK(direct.args[0].source_ea == kEa + 12u);
            CHECK(direct.args[0].stack_off == 0u);
            CHECK(direct.args[0].width_bits == 32);
            CHECK(direct.args[1].kind == CallArgFact::Kind::Gpr);
            CHECK(direct.args[1].gpr == Gpr32::Ecx);
            CHECK(direct.args[1].source_ea == kEa + 11u);
            CHECK(direct.args[1].stack_off == 4u);
            CHECK(direct.args[2].kind == CallArgFact::Kind::Imm32);
            CHECK(direct.args[2].imm == 7u);
            CHECK(direct.args[2].source_ea == kEa + 9u);
            CHECK(direct.args[2].stack_off == 8u);
        }
        CHECK(direct.has_cleanup);
        CHECK(direct.cleanup_ea == kEa + 18u);
        CHECK(direct.cleanup_bytes == 12u);
        CHECK(direct.fallthrough_ea == kEa + 18u);
        CHECK(direct.in_eh_funclet == false);
        CHECK(direct.return_consumption_analyzed == false);
        CHECK(direct.return_consumed.empty());

        const CallSiteFact& reg = facts.call_sites[1];
        CHECK(reg.ea == kEa + 21u);
        CHECK(reg.kind == CallTargetKind::Register);
        CHECK(reg.target_reg == Reg::ECX);
        CHECK(reg.args.empty());
        CHECK(!reg.has_cleanup);
        CHECK(reg.fallthrough_ea == kEa + 23u);
        CHECK(reg.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));

        const CallSiteFact& mem = facts.call_sites[2];
        CHECK(mem.ea == kEa + 23u);
        CHECK(mem.kind == CallTargetKind::Memory);
        CHECK(mem.target_has_base);
        CHECK(mem.target_base == Reg::EBP);
        CHECK(mem.target_disp == 8);
        CHECK(mem.args.empty());
        CHECK(!mem.has_cleanup);
        CHECK(mem.fallthrough_ea == kEa + 26u);
        CHECK(mem.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    }
    // direct_calls is derived only from Direct call_sites.
    CHECK(facts.direct_calls.size() == 1);
    if (facts.direct_calls.size() == 1) {
        const auto& call = facts.direct_calls[0];
        CHECK(call.call_ea == kEa + 13u);
        CHECK(call.target_ea == kEa + 18u);
        CHECK(call.args.size() == 3);
        if (call.args.size() == 3) {
            CHECK(call.args[0].gpr == Gpr32::Eax);
            CHECK(call.args[0].push_ea == kEa + 12u);
            CHECK(call.args[1].gpr == Gpr32::Ecx);
            CHECK(call.args[1].push_ea == kEa + 11u);
            CHECK(call.args[2].imm == 7u);
            CHECK(call.args[2].push_ea == kEa + 9u);
        }
        CHECK(call.has_cleanup && call.cleanup_bytes == 12u);
        CHECK(call.cleanup_ea == kEa + 18u);
    }
    CHECK(facts.exit_writes == RegSet::of(Reg::EAX).with(Reg::ECX));
    CHECK(facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    CHECK(facts.entry_live_in.mask() == 0);
    // stack_arg_reads come from direct EBP stack-argument reads; the opaque
    // call [ebp+8] target is recorded as a frame access (below), not as an
    // ABI stack-argument read (same rule as the old EH facts).
    CHECK(facts.stack_arg_reads.size() == 2);
    bool call_target_fact = false;
    for (const FrameAccessFact& access : facts.frame_accesses) {
        if (access.source_ea == kEa + 23u) {
            call_target_fact = true;
            CHECK(access.kind == FrameAccessKind::Read);
            CHECK(access.disp == 8);
            CHECK(access.stack_arg);
            CHECK(access.resolution == FrameAccessResolution::Fixed);
        }
    }
    CHECK(call_target_fact);
}

// --- prologue local seed (S1b M2) -----------------------------------------
void test_prologue_local_seed() {
    // Positive: push ebx save defines [ebp-4]; the later read has no missing
    // bytes and generation validation passes. The save push read is not a
    // value use (no live-in / gpr_reads for EBX).
    {
        constexpr guest_ea kEa = 0x70040000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x5B, 0x8B, 0x45, 0xFC,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.saved_restored.size() == 1);
        if (analysis.facts.saved_restored.size() == 1) {
            const auto& saved = analysis.facts.saved_restored[0];
            CHECK(saved.reg == Reg::EBX);
            CHECK(saved.save_ea == kEa + 3u);
            CHECK(saved.restore_eas.size() == 1 &&
                  saved.restore_eas[0] == kEa + 4u);
        }
        const InsnDefinednessFact* push_fact = find_fact(analysis, kEa + 3u);
        CHECK(push_fact != nullptr);
        if (push_fact != nullptr) {
            CHECK(push_fact->gpr_reads.empty());
        }
        const InsnDefinednessFact* read_fact = find_fact(analysis, kEa + 5u);
        CHECK(read_fact != nullptr);
        if (read_fact != nullptr) {
            CHECK(read_fact->local_accesses.size() == 1);
            if (read_fact->local_accesses.size() == 1) {
                const auto& access = read_fact->local_accesses[0];
                CHECK(access.read);
                CHECK(!access.write);
                CHECK(access.ebp_disp == -4);
                CHECK(access.width_bits == 32);
                CHECK(access.defined_before_mask == 0x0F);
                CHECK(access.missing_mask == 0);
            }
        }
        CHECK(analysis.facts.local_slots.size() == 1);
        if (analysis.facts.local_slots.size() == 1) {
            CHECK(analysis.facts.local_slots[0].ebp_disp == -4);
            CHECK(analysis.facts.local_slots[0].width_bits == 32);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
    }
    // Negative: sub esp,8 allocates stack space but is not a local seed.
    {
        constexpr guest_ea kEa = 0x70041000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45,
                             0xFC, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 6u);
        CHECK(has_local_read_missing(fact, -4, 0x0F));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::LocalReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 6u);
        CHECK(failure.local_disp == -4);
        CHECK(failure.missing_mask == 0x0F);
    }
    // Negative: push ebx seeds only [ebp-4]; reading [ebp-8] still misses.
    {
        constexpr guest_ea kEa = 0x70042000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x8B, 0x45, 0xF8, 0x5B,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 4u);
        CHECK(has_local_read_missing(fact, -8, 0x0F));
        CHECK(!has_local_read_missing(fact, -4, 0x0F));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::LocalReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 4u);
        CHECK(failure.local_disp == -8);
    }
}

// --- CFG join must-defined (S1b M1) ----------------------------------------
void test_join_must_defined() {
    // GPR: one path defines ECX, the other does not -> join read misses.
    {
        constexpr guest_ea kEa = 0x70050000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // push ebp; mov ebp,esp; mov eax,0; test eax,eax; jz +5;
        // mov ecx,1; mov edx,ecx; pop ebp; ret
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x05, 0xB9, 0x01, 0x00, 0x00,
                             0x00, 0x8B, 0xD1, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 17u);
        CHECK(has_gpr_read_missing(fact, Reg::ECX, 0x0F));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::GprReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 17u);
        CHECK(failure.reg == Reg::ECX);
        CHECK(failure.missing_mask == 0x0F);
    }
    // GPR positive: both paths define ECX -> join read is must-defined.
    {
        constexpr guest_ea kEa = 0x70051000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // ... jz +5 -> mov ecx,1 ; target: mov ecx,2 ; mov edx,ecx ; pop ; ret
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x05, 0xB9, 0x01, 0x00, 0x00,
                             0x00, 0xB9, 0x02, 0x00, 0x00, 0x00, 0x8B, 0xD1,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 22u);
        CHECK(has_gpr_read_missing(fact, Reg::ECX, 0x0F) == false);
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
    // Flags: one path clears tracked flags (sub esp), the other redefines.
    {
        constexpr guest_ea kEa = 0x70052000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // push ebp; mov ebp,esp; mov eax,0; test eax,eax; jz +5;
        // sub esp,8; jmp +0; jz +0; pop ebp; ret
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x05, 0x83, 0xEC, 0x08, 0xEB,
                             0x00, 0x74, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 17u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagZf) != 0);
        }
        GenerationValidationInputs inputs;
        inputs.enforce_gpr_definedness = false;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 17u);
        CHECK((failure.flags_missing & kFlagZf) != 0);
    }
    // Flags positive: both paths define flags before the join.
    {
        constexpr guest_ea kEa = 0x70053000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // push ebp; mov ebp,esp; mov eax,0; test eax,eax; jz +4;
        // test eax,eax; jmp +0; jz +0; pop ebp; ret
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x04, 0x85, 0xC0, 0xEB, 0x00,
                             0x74, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 16u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagZf) == 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
    }
    // Local: one path writes [ebp-4], the other does not -> join read misses.
    {
        constexpr guest_ea kEa = 0x70054000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // push ebp; mov ebp,esp; mov eax,0; test eax,eax; jz +5;
        // mov [ebp-4],eax; jmp +0; mov ecx,[ebp-4]; pop ebp; ret
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x05, 0x89, 0x45, 0xFC, 0xEB,
                             0x00, 0x8B, 0x4D, 0xFC, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 17u);
        CHECK(has_local_read_missing(fact, -4, 0x0F));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::LocalReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 17u);
        CHECK(failure.local_disp == -4);
        CHECK(failure.missing_mask == 0x0F);
    }
    // Local positive: both paths write [ebp-4] before the join.
    {
        constexpr guest_ea kEa = 0x70055000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // ... jz +5; mov [ebp-4],eax; jmp +0; target: mov [ebp-4],eax;
        // mov ecx,[ebp-4]; pop ebp; ret
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x05, 0x89, 0x45, 0xFC, 0xEB,
                             0x00, 0x89, 0x45, 0xFC, 0x8B, 0x4D, 0xFC, 0x5D,
                             0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 20u);
        CHECK(!has_local_read_missing(fact, -4, 0x0F));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
    }
}

// --- body fs:[0] fail-closed -----------------------------------------------
void test_body_fs0_negative() {
    // Standard EBP frame body: mov eax,fs:[0] is accepted by the union
    // classifier but rejected by the standard-frame structure/dataflow pass.
    expect_analyze_failure(
        {0x55, 0x8B, 0xEC, 0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0x5D,
         0xC3},
        0x70060000u, "gen.form_unsupported", 0x70060003u, "frame_body_fs0",
        "body fs0 read");
    expect_analyze_failure(
        {0x55, 0x8B, 0xEC, 0x64, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00, 0x5D,
         0xC3},
        0x70061000u, "gen.form_unsupported", 0x70061003u, "frame_body_fs0",
        "body fs0 write");
    // A standard frame produces no segment_accesses facts.
    {
        constexpr guest_ea kEa = 0x70062000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.segment_accesses.empty());
    }
}

// --- call-only / explicit write / saved exclusion views --------------------
void test_exit_writes_and_return_views() {
    // Call-only: exit_writes empty; return_defs includes call-clobbered GPRs.
    {
        constexpr guest_ea kEa = 0x70070000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.exit_writes.mask() == 0);
        CHECK(facts.return_defs ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(facts.return_outputs.size() == 6);
        if (facts.return_outputs.size() == 6) {
            CHECK(facts.return_outputs[0].reg == Reg::EAX);
            CHECK(facts.return_outputs[0].source ==
                  ReturnSourceKind::CallResult);
            CHECK(facts.return_outputs[0].source_ea == kEa + 3u);
            CHECK(facts.return_outputs[0].fully_defined);
            CHECK(facts.return_outputs[1].reg == Reg::ECX);
            CHECK(facts.return_outputs[1].source ==
                  ReturnSourceKind::CallResult);
            CHECK(facts.return_outputs[1].fully_defined);
            CHECK(facts.return_outputs[2].reg == Reg::EDX);
            CHECK(facts.return_outputs[2].source ==
                  ReturnSourceKind::CallResult);
            CHECK(facts.return_outputs[2].fully_defined);
            for (std::size_t i = 3; i < 6; ++i) {
                CHECK(facts.return_outputs[i].source ==
                      ReturnSourceKind::Incoming);
                CHECK(!facts.return_outputs[i].fully_defined);
            }
        }
        CHECK(facts.prologue_setup_writes.mask() == 0);
    }
    // Explicit EAX write: exit_writes is exactly {EAX}.
    {
        constexpr guest_ea kEa = 0x70071000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x2A, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(analysis.facts.return_defs == RegSet::of(Reg::EAX));
        CHECK(analysis.facts.return_outputs.size() == 6);
        if (analysis.facts.return_outputs.size() == 6) {
            CHECK(analysis.facts.return_outputs[0].source ==
                  ReturnSourceKind::Explicit);
            CHECK(analysis.facts.return_outputs[0].source_ea == kEa + 3u);
            CHECK(analysis.facts.return_outputs[0].fully_defined);
        }
    }
    // Saved register writes are excluded from exit_writes and return_defs.
    {
        constexpr guest_ea kEa = 0x70072000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0xBB, 0x05, 0x00, 0x00,
                             0x00, 0x5B, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.saved_restored.size() == 1);
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs.mask() == 0);
        CHECK(analysis.facts.return_outputs.size() == 6);
        if (analysis.facts.return_outputs.size() == 6) {
            const ReturnOutputFact& ebx = analysis.facts.return_outputs[3];
            CHECK(ebx.reg == Reg::EBX);
            CHECK(ebx.source == ReturnSourceKind::Incoming);
            CHECK(ebx.fully_defined);
        }
    }
}

// --- FunctionAnalysisOptions windows / exclusions --------------------------
void test_analysis_options_windows() {
    // Derived normal windows from a normalized exclusion; a jmp skips the gap.
    {
        constexpr guest_ea kEa = 0x70080000u;
        const std::array<u8, 9> code = {0x55, 0x8B, 0xEC, 0xEB, 0x02, 0x90,
                                        0x90, 0x5D, 0xC3};
        const std::array<EhFactsExclusion, 3> exclusions = {
            EhFactsExclusion{kEa + 5u, kEa + 7u,
                             EhFactsExclusionKind::Handler},
            EhFactsExclusion{kEa + 0x100u, kEa + 0x104u,
                             EhFactsExclusionKind::Other},
            EhFactsExclusion{kEa + 5u, kEa + 7u,
                             EhFactsExclusionKind::Handler},
        };
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        FunctionAnalysisOptions options;
        options.non_normal_ranges =
            std::span<const EhFactsExclusion>(exclusions.data(),
                                              exclusions.size());
        CHECK(age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &analysis, &diagnostic));
        CHECK(analysis.function_ea == kEa);
        CHECK(analysis.normal_ranges.size() == 2);
        if (analysis.normal_ranges.size() == 2) {
            CHECK(analysis.normal_ranges[0].begin == kEa);
            CHECK(analysis.normal_ranges[0].end == kEa + 5u);
            CHECK(analysis.normal_ranges[1].begin == kEa + 7u);
            CHECK(analysis.normal_ranges[1].end == kEa + 9u);
            CHECK(analysis.normal_ranges[0].role == RangeRole::NormalBody);
            CHECK(analysis.normal_ranges[1].role == RangeRole::NormalBody);
        }
        CHECK(analysis.excluded_ranges.size() == 2);
        if (analysis.excluded_ranges.size() == 2) {
            CHECK(analysis.excluded_ranges[0].begin == kEa + 5u);
            CHECK(analysis.excluded_ranges[0].end == kEa + 7u);
            CHECK(analysis.excluded_ranges[0].kind ==
                  EhFactsExclusionKind::Handler);
            CHECK(analysis.excluded_ranges[1].begin == kEa + 0x100u);
            CHECK(analysis.excluded_ranges[1].kind ==
                  EhFactsExclusionKind::Other);
        }
        CHECK(analysis.facts.eh_region.normal_code_windows ==
              analysis.normal_ranges);
        CHECK(analysis.facts.eh_region.excluded_ranges.size() ==
              analysis.excluded_ranges.size());
        for (std::size_t i = 0;
             i < analysis.facts.eh_region.excluded_ranges.size() &&
             i < analysis.excluded_ranges.size();
             ++i) {
            CHECK(analysis.facts.eh_region.excluded_ranges[i].begin ==
                  analysis.excluded_ranges[i].begin);
            CHECK(analysis.facts.eh_region.excluded_ranges[i].end ==
                  analysis.excluded_ranges[i].end);
            CHECK(analysis.facts.eh_region.excluded_ranges[i].kind ==
                  analysis.excluded_ranges[i].kind);
        }
        CHECK(analysis.insns.size() == 5);
        const std::array<guest_ea, 5> expected_eas = {
            kEa, kEa + 1u, kEa + 3u, kEa + 7u, kEa + 8u};
        for (std::size_t i = 0;
             i < analysis.insns.size() && i < expected_eas.size(); ++i) {
            CHECK(analysis.insns[i].insn.ea == expected_eas[i]);
        }
    }
    // Explicit normal windows are authoritative; exclusions must be disjoint.
    {
        constexpr guest_ea kEa = 0x70081000u;
        const std::array<u8, 5> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const std::array<CodeRange, 1> normal = {
            CodeRange{kEa, kEa + 5u, 0, RangeRole::NormalBody}};
        const std::array<EhFactsExclusion, 1> disjoint = {
            EhFactsExclusion{kEa + 0x200u, kEa + 0x204u,
                             EhFactsExclusionKind::CleanupAction}};
        FunctionAnalysisOptions options;
        options.normal_ranges = std::span<const CodeRange>(normal.data(), 1);
        options.non_normal_ranges =
            std::span<const EhFactsExclusion>(disjoint.data(), 1);
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &analysis, &diagnostic));
        CHECK(analysis.normal_ranges ==
              std::vector<CodeRange>(normal.begin(), normal.end()));
        CHECK(analysis.excluded_ranges.size() == 1);
    }
    // Overlap between normal windows and an exclusion fails atomically.
    {
        constexpr guest_ea kEa = 0x70082000u;
        const std::array<u8, 5> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const std::array<CodeRange, 1> normal = {
            CodeRange{kEa, kEa + 5u, 0, RangeRole::NormalBody}};
        const std::array<EhFactsExclusion, 1> overlap = {
            EhFactsExclusion{kEa + 3u, kEa + 4u,
                             EhFactsExclusionKind::Handler}};
        FunctionAnalysis sentinel;
        sentinel.function_ea = 0xDEADBEEFu;
        const FunctionAnalysis before = sentinel;
        FunctionAnalysisOptions options;
        options.normal_ranges = std::span<const CodeRange>(normal.data(), 1);
        options.non_normal_ranges =
            std::span<const EhFactsExclusion>(overlap.data(), 1);
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &sentinel, &diagnostic));
        CHECK(diagnostic.code == "gen.layout_mismatch");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "gen_function_range");
        CHECK(!diagnostic.insn_ea.has_value());
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.normal_ranges == before.normal_ranges);
    }
    // Entry covered by an exclusion fails atomically.
    {
        constexpr guest_ea kEa = 0x70083000u;
        const std::array<u8, 5> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const std::array<EhFactsExclusion, 1> covers_entry = {
            EhFactsExclusion{kEa, kEa + 1u,
                             EhFactsExclusionKind::Handler}};
        FunctionAnalysis sentinel;
        sentinel.function_ea = 0xDEADBEEFu;
        FunctionAnalysisOptions options;
        options.non_normal_ranges =
            std::span<const EhFactsExclusion>(covers_entry.data(), 1);
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &sentinel, &diagnostic));
        CHECK(diagnostic.code == "gen.layout_mismatch");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "gen_function_range");
        CHECK(!diagnostic.insn_ea.has_value());
        CHECK(sentinel.function_ea == 0xDEADBEEFu);
    }
    // Both windows empty fails with the canonical range diagnostic and leaves
    // the output sentinel untouched.
    {
        constexpr guest_ea kEa = 0x70084000u;
        const std::array<u8, 5> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        FunctionAnalysis sentinel;
        sentinel.function_ea = 0xDEADBEEFu;
        sentinel.normal_ranges.push_back(
            CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
        sentinel.facts.exit_writes = RegSet::of(Reg::EDI);
        const FunctionAnalysis before = sentinel;
        FunctionAnalysisOptions options;
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &sentinel, &diagnostic));
        CHECK(diagnostic.code == "gen.layout_mismatch");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "gen_function_range");
        CHECK(!diagnostic.insn_ea.has_value());
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.normal_ranges == before.normal_ranges);
        CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
    }
    // Empty or reversed exclusion fails with the canonical range diagnostic
    // and leaves the output sentinel untouched.
    {
        constexpr guest_ea kEa = 0x70085000u;
        const std::array<u8, 9> code = {0x55, 0x8B, 0xEC, 0xEB, 0x02, 0x90,
                                        0x90, 0x5D, 0xC3};
        const std::array<EhFactsExclusion, 1> bad = {
            EhFactsExclusion{kEa + 7u, kEa + 5u,
                             EhFactsExclusionKind::Handler}};
        FunctionAnalysis sentinel;
        sentinel.function_ea = 0xDEADBEEFu;
        sentinel.normal_ranges.push_back(
            CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
        sentinel.facts.exit_writes = RegSet::of(Reg::EDI);
        const FunctionAnalysis before = sentinel;
        FunctionAnalysisOptions options;
        options.non_normal_ranges =
            std::span<const EhFactsExclusion>(bad.data(), 1);
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &sentinel, &diagnostic));
        CHECK(diagnostic.code == "gen.layout_mismatch");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "gen_function_range");
        CHECK(!diagnostic.insn_ea.has_value());
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.normal_ranges == before.normal_ranges);
        CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
    }
}

// --- M1: prologue control-flow fail-closed ---------------------------------
void test_prologue_control_flow_fail_closed() {
    // jz 0: a branch back to the function entry (instruction index 0) is
    // rejected at the branching instruction with the named frame_prologue
    // form instead of re-entering with the post-prologue state.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                            0x85, 0xC0, 0x74, 0xF4, 0x5D, 0xC3},
                           0x70063000u, "gen.form_unsupported", 0x7006300Au,
                           "frame_prologue", "jz 0 back edge to entry");
    // jz into a prologue sub esp,imm (instruction index 2).
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0xB8, 0x00,
                            0x00, 0x00, 0x00, 0x85, 0xC0, 0x74, 0xF4, 0x5D,
                            0xC3},
                           0x70063100u, "gen.form_unsupported", 0x7006310Du,
                           "frame_prologue", "jz into prologue sub esp");
    // jz into a prologue callee-saved save push (instruction index 2).
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x53, 0xB8, 0x00, 0x00, 0x00,
                            0x00, 0x85, 0xC0, 0x74, 0xF6, 0x5B, 0x5D, 0xC3},
                           0x70063200u, "gen.form_unsupported", 0x7006320Bu,
                           "frame_prologue", "jz into prologue save push");
    // A normal sequential prologue with sub esp and a save push still
    // succeeds.
    {
        constexpr guest_ea kEa = 0x70063300u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x53, 0x5B,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(diagnostic.code.empty());
        CHECK(analysis.facts.saved_restored.size() == 1);
        if (analysis.facts.saved_restored.size() == 1) {
            CHECK(analysis.facts.saved_restored[0].reg == Reg::EBX);
            CHECK(analysis.facts.saved_restored[0].save_ea == kEa + 6u);
        }
        CHECK(analysis.facts.call_sites.empty());
    }
    // A backward branch to body code after the prologue remains allowed.
    {
        constexpr guest_ea kEa = 0x70063400u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        // push ebp; mov ebp,esp; mov eax,0; test eax,eax; jz +0 (self/next);
        // pop ebp; ret  -- body-internal flow, not into the prologue.
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
    }
}

// --- M2/L: indexed address effects attached to regs/live-in/definedness ----
void test_indexed_address_effects() {
    constexpr guest_ea kEa = 0x70064000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    // push ebp; mov ebp,esp
    // mov eax,[ebp+ecx*4-0x10]      indexed read
    // add [ebp+ecx*4-0x10],eax      indexed RMW
    // mov [ebp+ecx*4-0x10],esp      indexed EspCapture
    // lea eax,[ecx+edx*4+0x10]      non-EBP LEA
    // mov [ebp-4],esp               fixed EspCapture
    // pop ebp; ret
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x8B, 0x44, 0x8D, 0xF0, 0x01, 0x44, 0x8D, 0xF0,
         0x89, 0x64, 0x8D, 0xF0, 0x8D, 0x44, 0x91, 0x10, 0x89, 0x65, 0xFC,
         0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    const FunctionFacts& facts = analysis.facts;

    // Index/base registers of indexed memory, indexed EspCapture and the
    // non-EBP LEA are real reads: they enter entry_live_in and the per-insn
    // definedness facts.
    CHECK(facts.entry_live_in == RegSet::of(Reg::ECX).with(Reg::EDX));
    const InsnDefinednessFact* read_fact = find_fact(analysis, kEa + 3u);
    CHECK(has_gpr_read_missing(read_fact, Reg::ECX, 0x0F));
    const InsnDefinednessFact* rmw_fact = find_fact(analysis, kEa + 7u);
    CHECK(has_gpr_read_missing(rmw_fact, Reg::ECX, 0x0F));
    const InsnDefinednessFact* capture_fact = find_fact(analysis, kEa + 11u);
    CHECK(has_gpr_read_missing(capture_fact, Reg::ECX, 0x0F));
    const InsnDefinednessFact* lea_fact_defined = find_fact(analysis, kEa + 15u);
    CHECK(has_gpr_read_missing(lea_fact_defined, Reg::ECX, 0x0F));
    CHECK(has_gpr_read_missing(lea_fact_defined, Reg::EDX, 0x0F));

    const ValidatedInsn* indexed_read = find_insn(analysis, kEa + 3u);
    CHECK(has_reg_effect(indexed_read, Gpr32::Ecx, true, false));
    CHECK(has_reg_effect(indexed_read, Gpr32::Eax, false, true));
    const ValidatedInsn* indexed_rmw = find_insn(analysis, kEa + 7u);
    CHECK(has_reg_effect(indexed_rmw, Gpr32::Ecx, true, false));
    CHECK(has_reg_effect(indexed_rmw, Gpr32::Eax, true, false));
    const ValidatedInsn* indexed_capture = find_insn(analysis, kEa + 11u);
    CHECK(has_reg_effect(indexed_capture, Gpr32::Ecx, true, false));
    // ESP capture has no value read/write of ESP in the effects.
    CHECK(!has_reg_effect(indexed_capture, Gpr32::Esp, true, false));
    CHECK(!has_reg_effect(indexed_capture, Gpr32::Esp, false, true));
    const ValidatedInsn* non_ebp_lea = find_insn(analysis, kEa + 15u);
    CHECK(has_reg_effect(non_ebp_lea, Gpr32::Ecx, true, false));
    CHECK(has_reg_effect(non_ebp_lea, Gpr32::Edx, true, false));
    CHECK(has_reg_effect(non_ebp_lea, Gpr32::Eax, false, true));

    // frame_accesses: indexed read/RMW/EspCapture fail closed; the fixed
    // EspCapture is Fixed and writes [ebp-4].
    CHECK(facts.frame_accesses.size() == 4);
    if (facts.frame_accesses.size() == 4) {
        const auto expect_indexed = [&](std::size_t index, guest_ea ea,
                                        FrameAccessKind kind) {
            const FrameAccessFact& access = facts.frame_accesses[index];
            CHECK(access.source_ea == ea);
            CHECK(access.kind == kind);
            CHECK(access.base == Reg::EBP);
            CHECK(access.disp == -0x10);
            CHECK(access.has_index);
            CHECK(access.index == Reg::ECX);
            CHECK(access.scale == 4);
            CHECK(access.width_bits == 32);
            CHECK(access.resolution ==
                  FrameAccessResolution::DynamicUnresolved);
            CHECK(access.dynamic_address);
            CHECK(access.fail_closed);
            CHECK(!access.has_envelope);
            CHECK(!access.stack_arg);
        };
        expect_indexed(0, kEa + 3u, FrameAccessKind::Read);
        expect_indexed(1, kEa + 7u, FrameAccessKind::ReadModifyWrite);
        expect_indexed(2, kEa + 11u, FrameAccessKind::EspCapture);
        const FrameAccessFact& fixed_capture = facts.frame_accesses[3];
        CHECK(fixed_capture.source_ea == kEa + 19u);
        CHECK(fixed_capture.kind == FrameAccessKind::EspCapture);
        CHECK(fixed_capture.disp == -4);
        CHECK(!fixed_capture.has_index);
        CHECK(fixed_capture.width_bits == 32);
        CHECK(fixed_capture.resolution == FrameAccessResolution::Fixed);
        CHECK(!fixed_capture.dynamic_address);
        CHECK(!fixed_capture.fail_closed);
        CHECK(!fixed_capture.stack_arg);
    }
    CHECK(facts.lea_facts.size() == 1);
    if (facts.lea_facts.size() == 1) {
        const LeaFact& lea = facts.lea_facts[0];
        CHECK(lea.site_ea == kEa + 15u);
        CHECK(lea.dst == Reg::EAX);
        CHECK(lea.has_base);
        CHECK(lea.base == Reg::ECX);
        CHECK(lea.has_index);
        CHECK(lea.index == Reg::EDX);
        CHECK(lea.scale == 4);
        CHECK(lea.disp == 0x10);
        CHECK(!lea.ebp_relative);
        CHECK(!lea.stack_arg);
        CHECK(lea.ebp_disp == 0);
    }
    CHECK(facts.frame_local_aliases.empty());
    CHECK(facts.memory_reads.empty());
    CHECK(facts.memory_writes.empty());
    CHECK(facts.local_slots.size() == 1);
    if (facts.local_slots.size() == 1) {
        CHECK(facts.local_slots[0].ebp_disp == -4);
        CHECK(facts.local_slots[0].width_bits == 32);
    }
    const InsnDefinednessFact* fixed_capture_fact =
        find_fact(analysis, kEa + 19u);
    CHECK(fixed_capture_fact != nullptr);
    if (fixed_capture_fact != nullptr) {
        CHECK(fixed_capture_fact->local_accesses.size() == 1);
        if (fixed_capture_fact->local_accesses.size() == 1) {
            const auto& access = fixed_capture_fact->local_accesses[0];
            CHECK(access.write);
            CHECK(!access.read);
            CHECK(access.ebp_disp == -4);
            CHECK(access.missing_mask == 0);
        }
    }

    // The bridge converts the one fixed EspCapture and reports the three
    // indexed accesses as unresolved (false).
    std::vector<age::engine::threads::FrameAccessFact> out;
    std::vector<FrameAccessFact> unresolved;
    CHECK(!age::engine::codegen::frame_plan_accesses_from_facts(
        facts, &out, &unresolved));
    CHECK(out.size() == 1);
    CHECK(unresolved.size() == 3);
    if (out.size() == 1) {
        CHECK(out[0].site_ea == kEa + 19u);
        CHECK(out[0].kind ==
              age::engine::threads::FrameAccessKind::EspCapture);
        CHECK(out[0].low_disp == -4);
    }

    // With the entry live-ins allowed, the index reads are not missing GPR
    // uses and validation passes.
    GenerationValidationInputs inputs;
    inputs.allowed_entry_live_in =
        RegSet::of(Reg::ECX).with(Reg::EDX);
    GenerationValidationFailure failure;
    CHECK(age::engine::codegen::validate_generation_inputs(
        analysis, inputs, &failure));

    // Minimal review-M2 fixture: mov [ebp+ecx*4-0x10],esp is the only ECX
    // read, so the index read must appear in regs, entry_live_in and the
    // definedness fact (not only in frame_accesses).
    {
        constexpr guest_ea kCaptureEa = 0x70064100u;
        FunctionAnalysis capture_analysis;
        Diagnostic capture_diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x89, 0x64, 0x8D, 0xF0, 0x5D,
                             0xC3},
                            kCaptureEa, &capture_analysis,
                            &capture_diagnostic));
        CHECK(capture_analysis.facts.entry_live_in == RegSet::of(Reg::ECX));
        const InsnDefinednessFact* fact =
            find_fact(capture_analysis, kCaptureEa + 3u);
        CHECK(has_gpr_read_missing(fact, Reg::ECX, 0x0F));
        const ValidatedInsn* insn =
            find_insn(capture_analysis, kCaptureEa + 3u);
        CHECK(has_reg_effect(insn, Gpr32::Ecx, true, false));
        CHECK(capture_analysis.facts.frame_accesses.size() == 1);
        if (capture_analysis.facts.frame_accesses.size() == 1) {
            const FrameAccessFact& access =
                capture_analysis.facts.frame_accesses[0];
            CHECK(access.source_ea == kCaptureEa + 3u);
            CHECK(access.kind == FrameAccessKind::EspCapture);
            CHECK(access.has_index);
            CHECK(access.index == Reg::ECX);
            CHECK(access.scale == 4);
            CHECK(access.disp == -0x10);
            CHECK(access.resolution ==
                  FrameAccessResolution::DynamicUnresolved);
            CHECK(access.fail_closed);
        }
    }
}

// --- L: ordinary value pop after a restore is an after-restore use ----------
void test_value_pop_after_restore_use() {
    constexpr guest_ea kEa = 0x70065000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    // push ebp; mov ebp,esp; push ebx; pop ebx; push 0; pop ebx; pop ebp; ret
    // The second pop ebx is an ordinary value pop after EBX was restored.
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x5B, 0x6A, 0x00, 0x5B,
                         0x5D, 0xC3},
                        kEa, &analysis, &diagnostic));
    const InsnDefinednessFact* fact = find_fact(analysis, kEa + 7u);
    CHECK(fact != nullptr);
    if (fact != nullptr) {
        CHECK(fact->after_restore_uses.size() == 1);
        if (fact->after_restore_uses.size() == 1) {
            const auto& use = fact->after_restore_uses[0];
            CHECK(use.reg == Reg::EBX);
            CHECK(use.write);
            CHECK(use.byte_offset == 0);
            CHECK(use.width_bits == 32);
        }
    }
    GenerationValidationInputs inputs;
    GenerationValidationFailure failure;
    CHECK(!age::engine::codegen::validate_generation_inputs(
        analysis, inputs, &failure));
    CHECK(failure.kind ==
          GenerationValidationFailureKind::GprWriteAfterRestore);
    CHECK(failure.insn_ea == kEa + 7u);
    CHECK(failure.reg == Reg::EBX);
}

// --- failure atomicity / single classification payload ---------------------
void test_failure_atomicity_and_single_classification() {
    constexpr guest_ea kEa = 0x70090000u;
    FunctionAnalysis sentinel;
    sentinel.function_ea = 0xDEADBEEFu;
    sentinel.normal_ranges.push_back(
        CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
    sentinel.excluded_ranges.push_back(
        EhFactsExclusion{0x3333u, 0x4444u, EhFactsExclusionKind::Handler});
    sentinel.facts.exit_writes = RegSet::of(Reg::EDI);
    sentinel.facts.frame_accesses.push_back(FrameAccessFact{});
    const FunctionAnalysis before = sentinel;

    // Instruction-level classification failure (leave) at the exact EA.
    {
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xC9, 0x5D, 0xC3}), kEa, &sentinel,
            &diagnostic));
        CHECK(diagnostic.code == "gen.form_unsupported");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "gen_instruction");
        CHECK(diagnostic.fn_ea == kEa);
        CHECK(diagnostic.insn_ea.has_value() &&
              diagnostic.insn_ea.value() == kEa + 3u);
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.normal_ranges == before.normal_ranges);
        CHECK(sentinel.excluded_ranges.size() ==
              before.excluded_ranges.size());
        CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
        CHECK(sentinel.facts.frame_accesses.size() ==
              before.facts.frame_accesses.size());
        CHECK(sentinel.facts.call_sites.empty());
    }
    // Structure failure (second pop ebp) at the exact EA, sentinel untouched.
    {
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0x5D, 0x5D, 0xC3}), kEa, &sentinel,
            &diagnostic));
        CHECK(diagnostic.code == "gen.form_unsupported");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "frame_epilogue");
        CHECK(diagnostic.fn_ea == kEa);
        CHECK(diagnostic.insn_ea.has_value() &&
              diagnostic.insn_ea.value() == kEa + 4u);
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
        CHECK(sentinel.facts.frame_accesses.size() ==
              before.facts.frame_accesses.size());
    }
    // Missing standard EBP prologue is a function-level frame_prologue.
    {
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            code_of({0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}), kEa, &sentinel,
            &diagnostic));
        CHECK(diagnostic.code == "gen.form_unsupported");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "frame_prologue");
        CHECK(diagnostic.fn_ea == kEa);
        CHECK(!diagnostic.insn_ea.has_value());
        CHECK(sentinel.function_ea == before.function_ea);
    }
    // Single classification payload: analysis.insns is constructed from the
    // CFG effects and authoritative roles are synced to cfg.facts.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04, 0x5D,
                             0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.insns.size() == analysis.cfg.insns.size());
        for (std::size_t i = 0; i < analysis.insns.size(); ++i) {
            CHECK(analysis.cfg.insns[i].effects.has_value());
            CHECK(analysis.insns[i].role ==
                  analysis.cfg.insns[i].facts.role);
            CHECK(analysis.insns[i].structure ==
                  analysis.cfg.insns[i].facts.structure);
            CHECK(analysis.insns[i].flags.read ==
                  analysis.cfg.insns[i].facts.flags.read);
            CHECK(analysis.insns[i].flags.written ==
                  analysis.cfg.insns[i].facts.flags.written);
            CHECK(analysis.insns[i].flags.undefined ==
                  analysis.cfg.insns[i].facts.flags.undefined);
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 6u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* call = find_insn(analysis, kEa + 7u);
        CHECK(call != nullptr &&
              call->structure == StructuralKind::CallDirect);
        const ValidatedInsn* add = find_insn(analysis, kEa + 12u);
        CHECK(add != nullptr &&
              add->structure == StructuralKind::AddEspImm);
    }
}

}  // namespace

int main() {
    test_union_validation_matrix();
    test_standard_frame_union_forms();
    test_frame_accesses_and_lea();
    test_call_sites_all_kinds();
    test_prologue_local_seed();
    test_join_must_defined();
    test_body_fs0_negative();
    test_exit_writes_and_return_views();
    test_analysis_options_windows();
    test_prologue_control_flow_fail_closed();
    test_indexed_address_effects();
    test_value_pop_after_restore_use();
    test_failure_atomicity_and_single_classification();

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "unified_analyzer_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "unified_analyzer_probe: OK (%d checks; union classifier, single "
        "classification, standard EBP dataflow, call_sites, frame accesses, "
        "LEA, prologue seed, join must-defined, fs0 fail-closed, options "
        "windows)\n",
        g_checks);
    return 0;
}
