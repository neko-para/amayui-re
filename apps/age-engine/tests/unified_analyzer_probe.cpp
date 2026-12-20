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

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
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
using age::engine::codegen::EhFramePrologueFacts;
using age::engine::codegen::SavedRestored;
using age::engine::codegen::SegmentAccessFact;
using age::engine::codegen::FrameAccessFact;
using age::engine::codegen::FrameAccessKind;
using age::engine::codegen::FrameAccessResolution;
using age::engine::codegen::FrameLocalAlias;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionAnalysisOptions;
using age::engine::codegen::FunctionFacts;
using age::engine::codegen::FrontendWindowResult;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationFailureKind;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::Gpr32;
using age::engine::codegen::InsnDefinednessFact;
using age::engine::codegen::LeaFact;
using age::engine::codegen::LocalSlotFact;
using age::engine::codegen::MemoryWrite;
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

bool analyze_bytes(const std::vector<u8>& bytes, guest_ea ea,
                   FunctionAnalysis* analysis, Diagnostic* diagnostic) {
    return age::engine::codegen::analyze_function(
        std::span<const u8>(bytes.data(), bytes.size()), ea, analysis,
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
                            const char* expected_form, const char* label,
                            const char* expected_reason = nullptr) {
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
    if (expected_reason != nullptr &&
        diagnostic.reason.find(expected_reason) == std::string::npos) {
        std::fprintf(stderr, "FAIL %s: reason=%s expected substring=%s\n",
                     label, diagnostic.reason.c_str(), expected_reason);
        ++g_failures;
        return false;
    }
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.severity == "error");
    return true;
}

bool expect_analyze_failure(const std::vector<u8>& bytes, guest_ea ea,
                            const char* expected_code,
                            std::optional<guest_ea> expected_insn_ea,
                            const char* expected_form, const char* label,
                            const char* expected_reason = nullptr) {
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
                     "FAIL %s: code=%s insn_ea=%s expected code=%s "
                     "insn_ea=%s (reason=%s)\n",
                     label, diagnostic.code.c_str(),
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
    if (expected_reason != nullptr &&
        diagnostic.reason.find(expected_reason) == std::string::npos) {
        std::fprintf(stderr, "FAIL %s: reason=%s expected substring=%s\n",
                     label, diagnostic.reason.c_str(), expected_reason);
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
    accept({0xC1, 0xE0, 0x10}, "shl eax,10h");
    const auto rol = accept({0xC1, 0xC0, 0x0B}, "rol eax,0Bh");
    if (rol.has_value()) {
        CHECK(rol->insn.op == Op::Rol);
        CHECK(rol->insn.operand_count == 2);
        CHECK(has_reg_effect(&*rol, Gpr32::Eax, true, true));
        CHECK(rol->flags.read == 0);
        CHECK(rol->flags.written == kFlagCf);
        CHECK(rol->flags.undefined == kFlagOf);
    }
    const auto rol_one = accept({0xC1, 0xC0, 0x01}, "rol eax,1");
    if (rol_one.has_value()) {
        CHECK(rol_one->insn.op == Op::Rol);
        CHECK(rol_one->flags.read == 0);
        CHECK(rol_one->flags.written == (kFlagCf | kFlagOf));
        CHECK(rol_one->flags.undefined == 0);
    }
    const auto rol_zero = accept({0xC1, 0xC0, 0x20}, "rol eax,0x20");
    if (rol_zero.has_value()) {
        CHECK(rol_zero->insn.op == Op::Rol);
        CHECK(has_reg_effect(&*rol_zero, Gpr32::Eax, true, true));
        CHECK(rol_zero->flags.read == 0);
        CHECK(rol_zero->flags.written == 0);
        CHECK(rol_zero->flags.undefined == 0);
    }
    accept({0xF7, 0xE2}, "mul edx");
    accept({0x0F, 0x90, 0xC1}, "seto cl");
    accept({0xF7, 0xD9}, "neg ecx");
    const auto cdq = accept({0x99}, "cdq");
    if (cdq.has_value()) {
        CHECK(cdq->insn.op == Op::Cdq);
        CHECK(cdq->insn.operand_count == 0);
        CHECK(cdq->regs.size() == 2);
        CHECK(has_reg_effect(&*cdq, Gpr32::Eax, true, false));
        CHECK(has_reg_effect(&*cdq, Gpr32::Edx, false, true));
        CHECK(cdq->flags.read == 0);
        CHECK(cdq->flags.written == 0);
        CHECK(cdq->flags.undefined == 0);
    }
    const auto idiv = accept({0xF7, 0xF9}, "idiv ecx");
    if (idiv.has_value()) {
        CHECK(idiv->insn.op == Op::Idv);
        CHECK(idiv->insn.operand_count == 1);
        CHECK(idiv->regs.size() == 5);
        CHECK(has_reg_effect(&*idiv, Gpr32::Eax, true, false));
        CHECK(has_reg_effect(&*idiv, Gpr32::Edx, true, false));
        CHECK(has_reg_effect(&*idiv, Gpr32::Ecx, true, false));
        CHECK(has_reg_effect(&*idiv, Gpr32::Eax, false, true));
        CHECK(has_reg_effect(&*idiv, Gpr32::Edx, false, true));
        CHECK(idiv->flags.read == 0);
        CHECK(idiv->flags.written == 0);
        CHECK(idiv->flags.undefined == age::engine::codegen::kArithmeticFlags);
        for (const auto& effect : idiv->regs) {
            CHECK(effect.width_bits == 32);
            CHECK(effect.byte_offset == 0);
        }
    }
    // A divisor that is already EAX/EDX does not duplicate the implicit read.
    const auto idiv_edx = accept({0xF7, 0xFA}, "idiv edx");
    if (idiv_edx.has_value()) {
        CHECK(idiv_edx->insn.op == Op::Idv);
        CHECK(idiv_edx->regs.size() == 4);
        CHECK(has_reg_effect(&*idiv_edx, Gpr32::Eax, true, false));
        CHECK(has_reg_effect(&*idiv_edx, Gpr32::Edx, true, false));
        CHECK(has_reg_effect(&*idiv_edx, Gpr32::Eax, false, true));
        CHECK(has_reg_effect(&*idiv_edx, Gpr32::Edx, false, true));
    }
    accept({0xF3, 0xAB}, "rep stosd");
    accept({0x83, 0xC4, 0x08}, "add esp,8");
    accept({0x83, 0xEC, 0x08}, "sub esp,8");
    accept({0x50}, "push eax");
    accept({0x51}, "push ecx");
    accept({0x55}, "push ebp");
    accept({0x6A, 0x07}, "push imm8");
    accept({0x68, 0x03, 0x00, 0x00, 0x00}, "push imm32");
    const auto push_mem = accept({0xFF, 0x75, 0x08}, "push [ebp+8]");
    if (push_mem.has_value()) {
        CHECK(push_mem->is_push);
        CHECK(!push_mem->push_reg);
        CHECK(!push_mem->push_imm);
        CHECK(push_mem->mem.has_value());
        if (push_mem->mem.has_value()) {
            CHECK(push_mem->mem->kind == ValidatedMemKind::StackArg);
            CHECK(push_mem->mem->width_bits == 32);
            CHECK(push_mem->mem->has_base);
            CHECK(push_mem->mem->base == Gpr32::Ebp);
            CHECK(!push_mem->mem->has_index);
            CHECK(push_mem->mem->disp == 8);
            CHECK(push_mem->mem->read);
            CHECK(!push_mem->mem->write);
        }
    }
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
    // LEA-only base-less indexed address form: index*scale+disp.
    const auto lea_indexed =
        accept({0x8D, 0x0C, 0x85, 0x04, 0x00, 0x00, 0x00},
               "lea ecx,ds:4[eax*4]");
    if (lea_indexed.has_value()) {
        CHECK(lea_indexed->is_lea);
        CHECK(lea_indexed->lea_dst == Gpr32::Ecx);
        CHECK(lea_indexed->mem.has_value());
        if (lea_indexed->mem.has_value()) {
            CHECK(lea_indexed->mem->is_lea_address);
            CHECK(!lea_indexed->mem->has_base);
            CHECK(lea_indexed->mem->has_index);
            CHECK(lea_indexed->mem->index == Gpr32::Eax);
            CHECK(lea_indexed->mem->scale == 4);
            CHECK(lea_indexed->mem->disp == 4);
            CHECK(lea_indexed->mem->kind == ValidatedMemKind::General);
            CHECK(!lea_indexed->mem->read);
            CHECK(!lea_indexed->mem->write);
        }
        CHECK(has_reg_effect(&*lea_indexed, Gpr32::Eax, true, false));
        CHECK(has_reg_effect(&*lea_indexed, Gpr32::Ecx, false, true));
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
    const auto leave = accept({0xC9}, "leave");
    if (leave.has_value()) {
        CHECK(leave->role == age::engine::codegen::InsnRole::Structural);
        CHECK(leave->structure == StructuralKind::Leave);
        CHECK(leave->regs.empty());
        CHECK(!leave->is_push);
        CHECK(!leave->is_pop);
        CHECK(!leave->mem.has_value());
        CHECK(leave->flags.read == 0);
        CHECK(leave->flags.written == 0);
        CHECK(leave->flags.undefined == 0);
    }

    // Rejections (both-not forms and ESP/segment/prefix limits).
    expect_validate_failure({0x0F, 0xB6, 0xC0}, 0x70010000u,
                            "gen.form_unsupported", "movzx");
    expect_validate_failure({0x0F, 0xA4, 0xC8, 0x01}, 0x70010000u,
                            "gen.form_unsupported", "shld");
    expect_validate_failure({0xF7, 0x39}, 0x70010000u, "gen.form_unsupported",
                            "idiv [ecx]");
    expect_validate_failure({0xF7, 0xFD}, 0x70010000u, "gen.form_unsupported",
                            "idiv ebp");
    expect_validate_failure({0xF7, 0xFC}, 0x70010000u, "gen.form_unsupported",
                            "idiv esp");
    expect_validate_failure({0xF6, 0xF9}, 0x70010000u, "gen.form_unsupported",
                            "idiv r/m8");
    expect_validate_failure({0x66, 0xF7, 0xF9}, 0x70010000u,
                            "gen.form_unsupported", "idiv r/m16");
    expect_validate_failure({0xF7, 0xF1}, 0x70010000u, "gen.form_unsupported",
                            "div");
    expect_validate_failure({0xF7, 0xEA}, 0x70010000u, "gen.op_unclassified",
                            "imul");
    expect_validate_failure({0xF7, 0x21}, 0x70010000u, "gen.form_unsupported",
                            "mul [ecx]");
    expect_validate_failure({0xF7, 0xE5}, 0x70010000u, "gen.form_unsupported",
                            "mul ebp");
    expect_validate_failure({0x0F, 0x90, 0x00}, 0x70010000u,
                            "gen.form_unsupported", "seto [eax]");
    expect_validate_failure({0x0F, 0x90, 0xC4}, 0x70010000u,
                            "gen.form_unsupported", "seto ah");
    expect_validate_failure({0xF7, 0x19}, 0x70010000u, "gen.form_unsupported",
                            "neg [ecx]");
    expect_validate_failure({0xD3, 0xE0}, 0x70010000u, "gen.form_unsupported",
                            "shl eax,cl");
    expect_validate_failure({0xC1, 0x00, 0x0B}, 0x70010000u,
                            "gen.form_unsupported", "rol [eax],0Bh");
    expect_validate_failure({0xC0, 0xC0, 0x0B}, 0x70010000u,
                            "gen.form_unsupported", "rol al,0Bh");
    expect_validate_failure({0x66, 0xC1, 0xC0, 0x0B}, 0x70010000u,
                            "gen.form_unsupported", "rol ax,0Bh");
    expect_validate_failure({0xD3, 0xC0}, 0x70010000u, "gen.form_unsupported",
                            "rol eax,cl");
    expect_validate_failure({0xC1, 0xC5, 0x01}, 0x70010000u,
                            "gen.form_unsupported", "rol ebp,1");
    expect_validate_failure({0xC1, 0xC8, 0x01}, 0x70010000u,
                            "gen.op_unclassified", "ror eax,1");
    expect_validate_failure({0xC1, 0xD0, 0x01}, 0x70010000u,
                            "gen.op_unclassified", "rcl eax,1");
    expect_validate_failure({0xC1, 0xD8, 0x01}, 0x70010000u,
                            "gen.op_unclassified", "rcr eax,1");
    expect_validate_failure({0xAB}, 0x70010000u, "gen.form_unsupported",
                            "bare stosd");
    expect_validate_failure({0xF2, 0xAB}, 0x70010000u, "gen.form_unsupported",
                            "repne stosd");
    expect_validate_failure({0xAA}, 0x70010000u, "gen.op_unclassified",
                            "stosb");
    expect_validate_failure({0x66, 0xAB}, 0x70010000u,
                            "gen.form_unsupported", "stosw");
    expect_validate_failure({0xF3, 0xAA}, 0x70010000u,
                            "gen.form_unsupported", "rep stosb");
    expect_validate_failure({0xD9, 0x00}, 0x70010000u, "gen.form_unsupported",
                            "fld");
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
    expect_validate_failure({0x89, 0x04, 0x85, 0x78, 0x56, 0x34, 0x12},
                            0x70010000u, "gen.form_unsupported",
                            "absolute+index write");
    expect_validate_failure({0x66, 0x89, 0xC0}, 0x70010000u,
                            "gen.form_unsupported", "16-bit mov");
    expect_validate_failure({0x9A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
                            0x70010000u, "gen.form_unsupported", "call far");
    expect_validate_failure({0xFF, 0x20}, 0x70010000u,
                            "gen.form_unsupported", "indirect memory jmp");
    // Push memory is accepted only as a 32-bit [ebp+disp] stack-argument read.
    expect_validate_failure({0xFF, 0x33}, 0x70010000u,
                            "gen.form_unsupported", "push [ebx]");
    expect_validate_failure({0xFF, 0x35, 0x78, 0x56, 0x34, 0x12},
                            0x70010000u, "gen.form_unsupported",
                            "push [abs]");
    expect_validate_failure({0xFF, 0x75, 0xFC}, 0x70010000u,
                            "gen.form_unsupported", "push [ebp-4]");
    expect_validate_failure({0xFF, 0x75, 0x09}, 0x70010000u,
                            "gen.form_unsupported", "push [ebp+9]");
    expect_validate_failure({0xFF, 0x74, 0x8D, 0x08}, 0x70010000u,
                            "gen.form_unsupported", "push [ebp+ecx*4+8]");
    expect_validate_failure({0xFF, 0x74, 0x24, 0x04}, 0x70010000u,
                            "gen.esp_unsupported", "push [esp+4]");
    expect_validate_failure({0x66, 0xFF, 0x75, 0x08}, 0x70010000u,
                            "gen.form_unsupported", "16-bit push [ebp+8]");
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

// --- stack hint, dec/rmw analysis, conditional callee-saved save ------------
void test_stack_hint_dec_and_body_save() {
    constexpr guest_ea kEa = 0x7002A000u;
    Diagnostic diagnostic;
    const std::optional<ValidatedInsn> hint = validate_code(
        {0x8D, 0xA4, 0x24, 0x00, 0x00, 0x00, 0x00}, kEa, &diagnostic);
    CHECK(hint.has_value());
    if (hint.has_value()) {
        CHECK(hint->is_lea_esp_noop);
        CHECK(!hint->is_lea);
    }
    const std::optional<ValidatedInsn> dec = validate_code({0x49}, kEa, &diagnostic);
    CHECK(dec.has_value());
    if (dec.has_value()) {
        CHECK(dec->insn.op == Op::Dec);
        CHECK(dec->role == age::engine::codegen::InsnRole::Direct);
    }

    FunctionAnalysis analysis;
    Diagnostic analyze_diag;
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8D, 0xA4, 0x24, 0x00, 0x00, 0x00,
                         0x00, 0x56, 0x8B, 0x75, 0x08, 0xFF, 0x0E, 0x5E, 0x8B,
                         0xE5, 0x5D, 0xC3},
                        kEa, &analysis, &analyze_diag));
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.stack_arg_reads.size() == 1);
    if (facts.stack_arg_reads.size() == 1) {
        CHECK(facts.stack_arg_reads[0].ebp_disp == 8u);
        CHECK(facts.stack_arg_reads[0].width_bits == 32);
    }
    bool found_esi_save = false;
    for (const SavedRestored& saved : facts.saved_restored) {
        if (saved.reg != Reg::ESI) {
            continue;
        }
        found_esi_save = true;
        CHECK(saved.save_ea == kEa + 10u);
        CHECK(saved.restore_eas.size() == 1 &&
              saved.restore_eas[0] == kEa + 16u);
    }
    CHECK(found_esi_save);
    bool found_dec_write = false;
    for (const MemoryWrite& write : facts.memory_writes) {
        if (write.ea == kEa + 14u) {
            found_dec_write = true;
            CHECK(write.base == Reg::ESI);
            CHECK(write.width_bits == 32);
        }
    }
    CHECK(found_dec_write);
}

// --- direct tail jmp outside the hull is a tail-jump return ------------------
void test_tail_jump_return() {
    constexpr guest_ea kEa = 0x7002B000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes({0xB8, 0x01, 0x00, 0x00, 0x00, 0xE9, 0xF6, 0x00, 0x00,
                         0x00},
                        kEa, &analysis, &diagnostic));
    CHECK(analysis.facts.normal_returns.size() == 1);
    if (analysis.facts.normal_returns.size() == 1) {
        CHECK(analysis.facts.normal_returns[0].ea == kEa + 5u);
        CHECK(analysis.facts.normal_returns[0].tail_jump);
    }
    CHECK(analysis.facts.exit_writes.contains(Reg::EAX));

    // Indirect-register tail jmp (virtual dispatch) is also a terminal tail
    // return; the dynamic target is unknown.
    constexpr guest_ea kIndirectEa = 0x7002B100u;
    FunctionAnalysis indirect_analysis;
    Diagnostic indirect_diagnostic;
    CHECK(analyze_bytes({0x8B, 0xC1, 0xFF, 0xE0}, kIndirectEa, &indirect_analysis,
                        &indirect_diagnostic));
    CHECK(indirect_analysis.facts.normal_returns.size() == 1);
    if (indirect_analysis.facts.normal_returns.size() == 1) {
        CHECK(indirect_analysis.facts.normal_returns[0].ea == kIndirectEa + 2u);
        CHECK(indirect_analysis.facts.normal_returns[0].tail_jump);
    }
    CHECK(indirect_analysis.facts.exit_writes.contains(Reg::EAX));

    // A call at the end of the body (noreturn/tail call followed by int3
    // padding in the extent) is a terminal block; it is not a normal return.
    constexpr guest_ea kTerminalCallEa = 0x7002B200u;
    FunctionAnalysis terminal_call_analysis;
    Diagnostic terminal_call_diagnostic;
    const bool terminal_call_ok = analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x85, 0xC0, 0x74, 0x02, 0x5D, 0xC3, 0xE8, 0x00, 0x00,
         0x00, 0x00},
        kTerminalCallEa, &terminal_call_analysis, &terminal_call_diagnostic);
    if (!terminal_call_ok) {
        std::fprintf(stderr,
                     "terminal-call analyze failed code=%s form=%s reason=%s\n",
                     terminal_call_diagnostic.code.c_str(),
                     terminal_call_diagnostic.form.value_or("").c_str(),
                     terminal_call_diagnostic.reason.c_str());
    }
    CHECK(terminal_call_ok);
    CHECK(terminal_call_analysis.facts.normal_returns.size() == 1);
    CHECK(terminal_call_analysis.facts.call_sites.size() == 1);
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

// --- push cluster across a single mov ecx,r32 setup before a Direct call ---
void test_call_args_across_ecx_setup() {
    // Prologue saves EDI; a body `push edi` before `mov ecx,esi; call` is a
    // call argument (stack_off 0) and EDI's save/restore facts stay prologue.
    {
        constexpr guest_ea kEa = 0x700C0000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x57, 0xB8, 0x01, 0x00, 0x00,
                             0x00, 0x57, 0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00,
                             0x00, 0x5F, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Edi);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 9u);
            }
            CHECK(!site.has_cleanup);
        }
        const ValidatedInsn* body_push = find_insn(analysis, kEa + 9u);
        CHECK(body_push != nullptr &&
              body_push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 10u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Mov);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure == StructuralKind::None);
        }
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            const SavedRestored& saved = facts.saved_restored[0];
            CHECK(saved.reg == Reg::EDI);
            CHECK(saved.save_ea == kEa + 3u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 17u);
            }
        }
    }
    // Two pushes keep guest stack order: the last push is stack_off 0.
    {
        constexpr guest_ea kEa = 0x700C1000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x68, 0x22, 0x00, 0x00, 0x00, 0x89, 0xF1, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 0x22u);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 8u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x11u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 3u);
            }
        }
        const ValidatedInsn* first_push = find_insn(analysis, kEa + 3u);
        const ValidatedInsn* second_push = find_insn(analysis, kEa + 8u);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 13u);
        CHECK(first_push != nullptr &&
              first_push->structure == StructuralKind::PushCallArg);
        CHECK(second_push != nullptr &&
              second_push->structure == StructuralKind::PushCallArg);
        CHECK(setup != nullptr &&
              setup->role == age::engine::codegen::InsnRole::Direct);
    }
    // Positive: `push imm32; push ebx; mov ecx,[abs32]; call` in a standard
    // EBP frame whose prologue saves EBX. The absolute memory load is a valid
    // 32-bit ECX setup, so both pushes are collected and the setup stays an
    // ordinary Direct node.
    {
        constexpr guest_ea kEa = 0x700C1800u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x68, 0x34, 0x12, 0x00,
                             0x00, 0x53, 0x8B, 0x0D, 0x00, 0x00, 0x40, 0x00,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x08,
                             0xB8, 0x01, 0x00, 0x00, 0x00, 0x5B, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 16u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ebx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 9u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x1234u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 4u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == kEa + 21u);
            CHECK(site.cleanup_bytes == 8u);
        }
        const ValidatedInsn* imm_push = find_insn(analysis, kEa + 4u);
        const ValidatedInsn* ebx_push = find_insn(analysis, kEa + 9u);
        CHECK(imm_push != nullptr &&
              imm_push->structure == StructuralKind::PushCallArg);
        CHECK(ebx_push != nullptr &&
              ebx_push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 10u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Mov);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure == StructuralKind::None);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind == ValidatedMemKind::Absolute);
                CHECK(setup->mem->width_bits == 32);
                CHECK(setup->mem->read && !setup->mem->write);
                CHECK(!setup->mem->is_lea_address);
                CHECK(!setup->mem->has_base && !setup->mem->has_index);
            }
            CHECK(setup->regs.size() == 1);
            if (setup->regs.size() == 1) {
                CHECK(setup->regs[0].gpr == Gpr32::Ecx);
                CHECK(setup->regs[0].width_bits == 32);
                CHECK(setup->regs[0].byte_offset == 0);
                CHECK(!setup->regs[0].read && setup->regs[0].write);
            }
            CHECK(setup->flags.read == 0 && setup->flags.written == 0 &&
                  setup->flags.undefined == 0);
        }
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            const SavedRestored& saved = facts.saved_restored[0];
            CHECK(saved.reg == Reg::EBX);
            CHECK(saved.save_ea == kEa + 3u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 29u);
            }
        }
    }
    // Positive: same shape with `lea ecx,[ebp-4]` as the setup.
    {
        constexpr guest_ea kEa = 0x700C1C00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x68, 0x34, 0x12, 0x00,
                             0x00, 0x53, 0x8D, 0x4D, 0xFC, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x83, 0xC4, 0x08, 0xB8, 0x01, 0x00,
                             0x00, 0x00, 0x5B, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 13u);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ebx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 9u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x1234u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 4u);
            }
        }
        const ValidatedInsn* setup = find_insn(analysis, kEa + 10u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Lea);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure == StructuralKind::None);
            CHECK(setup->is_lea);
            CHECK(setup->lea_dst == Gpr32::Ecx);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind == ValidatedMemKind::StackLocal);
                CHECK(setup->mem->width_bits == 32);
                CHECK(setup->mem->is_lea_address);
                CHECK(!setup->mem->read && !setup->mem->write);
                CHECK(setup->mem->has_base &&
                      setup->mem->base == Gpr32::Ebp);
                CHECK(setup->mem->disp == -4);
            }
            CHECK(setup->regs.size() == 1);
            if (setup->regs.size() == 1) {
                CHECK(setup->regs[0].gpr == Gpr32::Ecx);
                CHECK(setup->regs[0].width_bits == 32);
                CHECK(setup->regs[0].byte_offset == 0);
                CHECK(!setup->regs[0].read && setup->regs[0].write);
            }
            CHECK(setup->flags.read == 0 && setup->flags.written == 0 &&
                  setup->flags.undefined == 0);
        }
    }
    // Positive: `lea ecx,[eax+0x10]` keeps the base-register read as well as
    // the ECX write.
    {
        constexpr guest_ea kEa = 0x700C1E00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x68, 0x34, 0x12, 0x00,
                             0x00, 0x53, 0x8D, 0x48, 0x10, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x83, 0xC4, 0x08, 0x5B, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 13u);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ebx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x1234u);
                CHECK(site.args[1].stack_off == 4u);
            }
        }
        const ValidatedInsn* setup = find_insn(analysis, kEa + 10u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Lea);
            CHECK(setup->is_lea && setup->lea_dst == Gpr32::Ecx);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind == ValidatedMemKind::General);
                CHECK(setup->mem->has_base &&
                      setup->mem->base == Gpr32::Eax);
                CHECK(setup->mem->disp == 0x10);
                CHECK(setup->mem->is_lea_address);
                CHECK(!setup->mem->read && !setup->mem->write);
            }
            CHECK(setup->regs.size() == 2);
            if (setup->regs.size() == 2) {
                bool read_eax = false;
                bool write_ecx = false;
                for (const auto& effect : setup->regs) {
                    CHECK(effect.width_bits == 32);
                    CHECK(effect.byte_offset == 0);
                    if (effect.read && !effect.write &&
                        effect.gpr == Gpr32::Eax) {
                        read_eax = true;
                    }
                    if (effect.write && !effect.read &&
                        effect.gpr == Gpr32::Ecx) {
                        write_ecx = true;
                    }
                }
                CHECK(read_eax && write_ecx);
            }
            CHECK(setup->flags.read == 0 && setup->flags.written == 0 &&
                  setup->flags.undefined == 0);
        }
    }
    // No prologue EDI save and no pop edi: the push must be claimed as a call
    // argument instead of being reclassified as a body save (which would fail
    // the missing-restore check).
    {
        constexpr guest_ea kEa = 0x700C2000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x57, 0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Edi);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 8u);
            }
        }
        bool edi_saved = false;
        for (const SavedRestored& saved : facts.saved_restored) {
            if (saved.reg == Reg::EDI) {
                edi_saved = true;
            }
        }
        CHECK(!edi_saved);
        const ValidatedInsn* body_push = find_insn(analysis, kEa + 8u);
        CHECK(body_push != nullptr &&
              body_push->structure == StructuralKind::PushCallArg);
    }
    // Negative: a different-register mov between the push and the ECX setup
    // interrupts collection.
    {
        constexpr guest_ea kEa = 0x700C3000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x89, 0xF2, 0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00,
                             0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: two consecutive mov ecx setups do not collect.
    {
        constexpr guest_ea kEa = 0x700C4000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x89, 0xF1, 0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00,
                             0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: a setup with no adjacent push does not set the cross-setup
    // fact.
    {
        constexpr guest_ea kEa = 0x700C5000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x89, 0xF1, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: pushing ECX itself across the setup is ambiguous (the pushed
    // value differs from the post-setup ECX), so the whole cross-setup
    // collection is abandoned and no push is marked as a call argument.
    {
        constexpr guest_ea kEa = 0x700C6000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x51, 0x89, 0xF1, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* push_ecx = find_insn(analysis, kEa + 3u);
        CHECK(push_ecx != nullptr &&
              push_ecx->structure == StructuralKind::PushCallArg);
    }
    // Negative: an unsaved callee-saved push with a matching later pop may be
    // a real body save, so cross-setup collection is abandoned and the push is
    // left to the original Save path.
    {
        constexpr guest_ea kEa = 0x700C7000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x57, 0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5F, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* push_edi = find_insn(analysis, kEa + 8u);
        CHECK(push_edi != nullptr &&
              push_edi->structure == StructuralKind::PushCalleeSaved);
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            const SavedRestored& saved = facts.saved_restored[0];
            CHECK(saved.reg == Reg::EDI);
            CHECK(saved.save_ea == kEa + 8u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 16u);
            }
        }
    }
    // Negative: Register calls keep the old collection rule (only Direct is
    // relaxed), so the setup interrupts the pushes and args stays empty.
    {
        constexpr guest_ea kEa = 0x700C8000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x50, 0x89, 0xF1, 0xFF, 0xD1, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: a different destination register (mov edx,esi) is not a
    // setup; the push is not collected across it.
    {
        constexpr guest_ea kEa = 0x700C9000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x89, 0xF2, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 3u);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 4u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        CHECK(setup != nullptr &&
              setup->role == age::engine::codegen::InsnRole::Direct);
    }
    // Negative: partial-width mov cl,al is accepted as an 8-bit move but is
    // not a 32-bit ECX setup, so the push is not collected.
    {
        constexpr guest_ea kEa = 0x700CA000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x88, 0xC1, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: a 16-bit mov cx,si is outside the unified classifier; the
    // setup-like instruction fails at its own EA with the classifier form.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x50, 0x66, 0x89, 0xF1, 0xE8,
                            0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                           0x700CB000u, "gen.form_unsupported",
                           0x700CB004u, "gen_instruction",
                           "16-bit mov ecx,si setup",
                           "legacy prefixes other than the fs segment "
                           "override");
    // Positive: a memory-source mov ecx,[ebp-4] is a valid 32-bit ECX setup;
    // the push is collected across it and the setup stays an ordinary node.
    {
        constexpr guest_ea kEa = 0x700CC000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x8B, 0x4D, 0xFC, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 7u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 3u);
            }
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 3u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 4u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Mov);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure == StructuralKind::None);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind == ValidatedMemKind::StackLocal);
                CHECK(setup->mem->width_bits == 32);
                CHECK(setup->mem->read && !setup->mem->write);
                CHECK(!setup->mem->is_lea_address);
                CHECK(setup->mem->has_base &&
                      setup->mem->base == Gpr32::Ebp);
                CHECK(setup->mem->disp == -4);
            }
            CHECK(setup->regs.size() == 1);
            if (setup->regs.size() == 1) {
                CHECK(setup->regs[0].gpr == Gpr32::Ecx);
                CHECK(setup->regs[0].width_bits == 32);
                CHECK(setup->regs[0].byte_offset == 0);
                CHECK(!setup->regs[0].read && setup->regs[0].write);
            }
            CHECK(setup->flags.read == 0 && setup->flags.written == 0 &&
                  setup->flags.undefined == 0);
        }
    }
    // Negative: a memory store that only reads ECX (mov [ebp-4],ecx) is not an
    // ECX setup; the push is not collected across it.
    {
        constexpr guest_ea kEa = 0x700CC100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x89, 0x4D, 0xFC, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 7u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* store = find_insn(analysis, kEa + 4u);
        CHECK(store != nullptr);
        if (store != nullptr) {
            CHECK(store->insn.op == Op::Mov);
            CHECK(store->mem.has_value());
            if (store->mem.has_value()) {
                CHECK(!store->mem->read && store->mem->write);
            }
        }
    }
    // Negative: a memory RMW (add [ebp-4],ecx) is not an ECX setup; the push
    // is not collected across it.
    {
        constexpr guest_ea kEa = 0x700CC200u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x01, 0x4D, 0xFC, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 7u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* rmw = find_insn(analysis, kEa + 4u);
        CHECK(rmw != nullptr);
        if (rmw != nullptr) {
            CHECK(rmw->mem.has_value());
            if (rmw->mem.has_value()) {
                CHECK(rmw->mem->read && rmw->mem->write);
            }
        }
    }
    // Negative: an immediate-source mov ecx,imm32 is not a register setup;
    // the push is not collected across it.
    {
        constexpr guest_ea kEa = 0x700CD000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0xB9, 0x78, 0x56, 0x34,
                             0x12, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Positive: a LEA into ECX is a valid 32-bit ECX setup; the push is
    // collected across it and the LEA stays an ordinary AddressOf node.
    {
        constexpr guest_ea kEa = 0x700CE000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x8D, 0x0E, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 6u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 3u);
            }
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 3u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 4u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Lea);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure == StructuralKind::None);
            CHECK(setup->is_lea && setup->lea_dst == Gpr32::Ecx);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind == ValidatedMemKind::General);
                CHECK(setup->mem->width_bits == 32);
                CHECK(setup->mem->is_lea_address);
                CHECK(!setup->mem->read && !setup->mem->write);
                CHECK(setup->mem->has_base &&
                      setup->mem->base == Gpr32::Esi);
                CHECK(setup->mem->disp == 0);
            }
            CHECK(setup->regs.size() == 2);
            if (setup->regs.size() == 2) {
                bool read_esi = false;
                bool write_ecx = false;
                for (const auto& effect : setup->regs) {
                    if (effect.width_bits != 32 ||
                        effect.byte_offset != 0) {
                        continue;
                    }
                    if (effect.read && !effect.write &&
                        effect.gpr == Gpr32::Esi) {
                        read_esi = true;
                    }
                    if (effect.write && !effect.read &&
                        effect.gpr == Gpr32::Ecx) {
                        write_ecx = true;
                    }
                }
                CHECK(read_esi && write_ecx);
            }
            CHECK(setup->flags.read == 0 && setup->flags.written == 0 &&
                  setup->flags.undefined == 0);
        }
    }
    // Negative: a memory setup that is not immediately before the call (a nop
    // separates them) is not consumed; the push is not collected.
    {
        constexpr guest_ea kEa = 0x700CE100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x8B, 0x0D, 0x00, 0x00,
                             0x10, 0x40, 0x90, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 11u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: mov ecx,esp is accepted as a value form but ESP is not an
    // allowed setup source, so the push is not collected.
    {
        constexpr guest_ea kEa = 0x700CF000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x8B, 0xCC, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: mov ecx,ebp is rejected by the unified classifier at the
    // setup-like instruction.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x50, 0x8B, 0xCD, 0xE8, 0x00,
                            0x00, 0x00, 0x00, 0x5D, 0xC3},
                           0x700D0000u, "gen.form_unsupported",
                           0x700D0004u, "gen_instruction",
                           "mov ecx,ebp setup",
                           "mov r32,ebp is not accepted");
    // Negative: a setup and the call in different CFG blocks (jmp +0 between
    // them) is not cross-setup adjacent; args stays empty.
    {
        constexpr guest_ea kEa = 0x700D1000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x89, 0xF1, 0xEB, 0x00,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 8u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
    }
    // Negative: a mov ecx,r32 placed in the EH prologue region is rejected by
    // the prologue grammar (not consumed as a call setup).
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x02, 0x19,
                            0x51, 0x00, 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00,
                            0x50, 0x89, 0xF1, 0xC3},
                           0x700D2000u, "gen.form_unsupported",
                           0x700D2011u, "eh_frame_prologue",
                           "mov ecx,esi in EH prologue",
                           "instruction is not a standard C++ EH "
                           "frame-setup operation");
}

// --- push cluster across pure argument value computations -----------------
void test_call_args_across_value_computation() {
    // Positive: _strncpy_s-shaped cluster. push eax; push edi; push 0x100;
    // lea ecx,[ebp-4]; push ecx; call; add esp,0x10. The LEA feeds the
    // immediately following push ECX and stays an ordinary LEA/Direct node.
    {
        constexpr guest_ea kEa = 0x70100000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x57, 0x68, 0x00, 0x01,
                             0x00, 0x00, 0x8D, 0x4D, 0xFC, 0x51, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x83, 0xC4, 0x10, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 14u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == kEa + 19u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 4);
            if (site.args.size() == 4) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 13u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x100u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 5u);
                CHECK(site.args[2].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[2].gpr == Gpr32::Edi);
                CHECK(site.args[2].stack_off == 8u);
                CHECK(site.args[2].source_ea == kEa + 4u);
                CHECK(site.args[3].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[3].gpr == Gpr32::Eax);
                CHECK(site.args[3].stack_off == 12u);
                CHECK(site.args[3].source_ea == kEa + 3u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == kEa + 19u);
            CHECK(site.cleanup_bytes == 16u);
        }
        const ValidatedInsn* lea = find_insn(analysis, kEa + 10u);
        CHECK(lea != nullptr);
        if (lea != nullptr) {
            CHECK(lea->insn.op == Op::Lea);
            CHECK(lea->role == age::engine::codegen::InsnRole::Direct);
            CHECK(lea->structure == StructuralKind::None);
            CHECK(lea->is_lea);
            CHECK(lea->lea_dst == Gpr32::Ecx);
        }
        for (const guest_ea push_ea :
             {kEa + 3u, kEa + 4u, kEa + 5u, kEa + 13u}) {
            const ValidatedInsn* push = find_insn(analysis, push_ea);
            CHECK(push != nullptr &&
                  push->structure == StructuralKind::PushCallArg);
        }
    }
    // Positive: mov ecx,[ebp+8] is a verified memory read feeding push ecx.
    {
        constexpr guest_ea kEa = 0x70101000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x01, 0x8B, 0x4D, 0x08,
                             0x51, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 9u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 8u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 1u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 3u);
            }
        }
        const ValidatedInsn* load = find_insn(analysis, kEa + 5u);
        CHECK(load != nullptr && load->insn.op == Op::Mov &&
              load->role == age::engine::codegen::InsnRole::Direct);
    }
    // Positive: mov eax,imm32 feeding push eax.
    {
        constexpr guest_ea kEa = 0x70102000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x01, 0xB8, 0x22, 0x00,
                             0x00, 0x00, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 11u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 10u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 1u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 3u);
            }
        }
    }
    // Positive: xor ecx,ecx (zeroing idiom) feeding push ecx; the pushed ECX
    // is a real call argument, not rejected by the this-setup ECX rule.
    {
        constexpr guest_ea kEa = 0x70103000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x01, 0x31, 0xC9, 0x51,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 8u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 7u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 1u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 3u);
            }
        }
        const ValidatedInsn* zero = find_insn(analysis, kEa + 5u);
        CHECK(zero != nullptr && zero->insn.op == Op::Xor &&
              zero->role == age::engine::codegen::InsnRole::Direct);
    }
    // Positive: same-register compute chain (mov eax,2; add eax,3) feeding
    // push eax; both computations are retained.
    {
        constexpr guest_ea kEa = 0x70104000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x01, 0xB8, 0x02, 0x00,
                             0x00, 0x00, 0x83, 0xC0, 0x03, 0x50, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 14u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 13u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 1u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 3u);
            }
        }
        const ValidatedInsn* init = find_insn(analysis, kEa + 5u);
        const ValidatedInsn* add = find_insn(analysis, kEa + 10u);
        CHECK(init != nullptr && init->insn.op == Op::Mov &&
              init->role == age::engine::codegen::InsnRole::Direct);
        CHECK(add != nullptr && add->insn.op == Op::Add &&
              add->role == age::engine::codegen::InsnRole::Direct);
    }
    // Positive: lea ecx,[ebp-4]; push ecx; call. The computation follows the
    // push in stack order but precedes it in code, so push ECX is a valid
    // value-computed call argument and the this-setup ECX rule does not apply.
    {
        constexpr guest_ea kEa = 0x70105000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8D, 0x4D, 0xFC, 0x51, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 7u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 6u);
            }
        }
        const ValidatedInsn* push_ecx = find_insn(analysis, kEa + 6u);
        CHECK(push_ecx != nullptr &&
              push_ecx->structure == StructuralKind::PushCallArg);
    }
    // Positive: value computation and this-setup can both be crossed; both
    // facts are set and the setup stays an ordinary node.
    {
        constexpr guest_ea kEa = 0x70106000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xBE, 0x34, 0x12, 0x00, 0x00,
                             0x6A, 0x11, 0xB8, 0x22, 0x00, 0x00, 0x00, 0x50,
                             0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D,
                             0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 18u);
            CHECK(site.args_across_value_computation);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 15u);
                CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x11u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kEa + 8u);
            }
        }
        const ValidatedInsn* setup = find_insn(analysis, kEa + 16u);
        CHECK(setup != nullptr && setup->insn.op == Op::Mov &&
              setup->role == age::engine::codegen::InsnRole::Direct &&
              setup->structure == StructuralKind::None);
    }
    // Negative: the immediately preceding compute writes a different register
    // than the latest push uses, so scanning stops at it.
    {
        constexpr guest_ea kEa = 0x70107000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x01, 0xBA, 0x02, 0x00,
                             0x00, 0x00, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 11u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 10u);
            }
        }
    }
    // Negative: a compute that does not feed the immediately adjacent push is
    // not skipped (here the push is ECX but the compute wrote EAX).
    {
        constexpr guest_ea kEa = 0x70108000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x01, 0xB8, 0x02, 0x00,
                             0x00, 0x00, 0x51, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 11u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kEa + 10u);
            }
        }
    }
    // Negative: a memory store between the compute/push cluster interrupts
    // collection (memory writes are never skipped).
    {
        constexpr guest_ea kEa = 0x70109000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x11, 0x89, 0x45, 0xFC,
                             0x51, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 9u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].source_ea == kEa + 8u);
            }
        }
    }
    // Negative: a nested call between the earlier push and the target call
    // interrupts collection; the earlier push belongs to the inner call.
    {
        constexpr guest_ea kEa = 0x7010A000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x51, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 2);
        if (analysis.facts.call_sites.size() == 2) {
            const CallSiteFact& inner = analysis.facts.call_sites[0];
            const CallSiteFact& outer = analysis.facts.call_sites[1];
            CHECK(inner.ea == kEa + 5u);
            CHECK(!inner.args_across_value_computation);
            CHECK(inner.args.size() == 1);
            CHECK(outer.ea == kEa + 11u);
            CHECK(!outer.args_across_value_computation);
            CHECK(!outer.args_across_ecx_setup);
            CHECK(outer.args.size() == 1);
            if (outer.args.size() == 1) {
                CHECK(outer.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(outer.args[0].gpr == Gpr32::Ecx);
                CHECK(outer.args[0].source_ea == kEa + 10u);
            }
        }
    }
    // Negative: a branch splits the CFG block, so the earlier push is not
    // collected across it.
    {
        constexpr guest_ea kEa = 0x7010B000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xEB, 0x00, 0x51,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 8u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].source_ea == kEa + 7u);
            }
        }
    }
    // Negative: a value computation in a predecessor CFG block is not skipped
    // across the block boundary, and the predecessor push is not collected.
    {
        constexpr guest_ea kEa = 0x7010C000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xB8, 0x22, 0x00,
                             0x00, 0x00, 0xEB, 0x00, 0x50, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 13u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].source_ea == kEa + 12u);
            }
        }
    }
    // Negative: prologue pushes (here the callee-saved push edi) are never
    // collected as call arguments across the prologue boundary.
    {
        constexpr guest_ea kEa = 0x7010D000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x57, 0x50, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x5F, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 5u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].source_ea == kEa + 4u);
            }
        }
        const ValidatedInsn* save = find_insn(analysis, kEa + 3u);
        CHECK(save != nullptr &&
              save->structure == StructuralKind::PushCalleeSaved);
    }
    // Negative: more than eight chained computations stop the scan, so the
    // earlier push beyond the ninth computation is not collected.
    {
        constexpr guest_ea kEa = 0x7010E000u;
        std::vector<u8> bytes = {0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xB8,
                                 0x00, 0x00, 0x00, 0x00};
        for (int i = 0; i < 8; ++i) {
            bytes.insert(bytes.end(), {0x83, 0xC0, 0x01});  // add eax,1
        }
        bytes.insert(bytes.end(),
                     {0x50, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3});
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(bytes, kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 35u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].source_ea == kEa + 34u);
            }
        }
    }
    // Negative: a supported value instruction outside the whitelist (shl)
    // stops the scan instead of being skipped.
    {
        constexpr guest_ea kEa = 0x7010F000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xD1, 0xE0, 0x50,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 8u);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Eax);
                CHECK(site.args[0].source_ea == kEa + 7u);
            }
        }
        const ValidatedInsn* shl = find_insn(analysis, kEa + 5u);
        CHECK(shl != nullptr && shl->insn.op == Op::Shl);
    }
    // Negative (clobber): the earlier push of the same register is stale
    // because the skipped LEA rewrites that register before the call; the
    // whole cluster is abandoned.
    {
        constexpr guest_ea kEa = 0x70110000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x50, 0x8D, 0x45, 0xFC, 0x50,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 8u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
            CHECK(!site.args_across_value_computation);
        }
        const ValidatedInsn* lea = find_insn(analysis, kEa + 4u);
        CHECK(lea != nullptr && lea->insn.op == Op::Lea &&
              lea->role == age::engine::codegen::InsnRole::Direct);
    }
    // Negative (clobber): push ecx; lea ecx,[ebp-4]; push ecx; call abandons
    // the cluster instead of silently treating both pushes as call-time ECX.
    {
        constexpr guest_ea kEa = 0x70111000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x51, 0x8D, 0x4D, 0xFC, 0x51,
                             0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const CallSiteFact& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kEa + 8u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
            CHECK(!site.args_across_value_computation);
        }
    }
    // Negative (save ambiguity): an unsaved callee-saved push with a later
    // pop is left to the original Save path when the cluster also crossed a
    // value computation.
    {
        constexpr guest_ea kEa = 0x70112000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x57, 0x8D, 0x4D, 0xFC, 0x51, 0xE8, 0x00, 0x00,
                             0x00, 0x00, 0x5F, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 13u);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
            CHECK(!site.args_across_value_computation);
        }
        const ValidatedInsn* push_edi = find_insn(analysis, kEa + 8u);
        CHECK(push_edi != nullptr &&
              push_edi->structure == StructuralKind::PushCalleeSaved);
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            const SavedRestored& saved = facts.saved_restored[0];
            CHECK(saved.reg == Reg::EDI);
            CHECK(saved.save_ea == kEa + 8u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 18u);
            }
        }
    }
}

// --- register-call target setup collected across --------------------------
void test_register_call_target_setup() {
    // Positive: push imm32; mov esi,[abs32]; call esi. The immediately
    // preceding absolute-memory target setup is skipped, the push is collected
    // as the candidate argument, and the setup stays an ordinary Direct node.
    {
        constexpr guest_ea kEa = 0x70120000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x8B, 0x35, 0x00, 0x50, 0x40, 0x00, 0xFF, 0xD6,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 14u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.target_reg == Reg::ESI);
            CHECK(site.target_reg_abs_source == 0x405000u);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 0x11u);
                CHECK(site.args[0].source_ea == kEa + 3u);
                CHECK(site.args[0].stack_off == 0u);
            }
            CHECK(!site.args_across_ecx_setup);
            CHECK(!site.args_across_value_computation);
            CHECK(!site.has_cleanup);
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 3u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* setup = find_insn(analysis, kEa + 8u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == Op::Mov);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure == StructuralKind::None);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind == ValidatedMemKind::Absolute);
                CHECK(setup->mem->width_bits == 32);
                CHECK(setup->mem->read && !setup->mem->write);
                CHECK(!setup->mem->has_base && !setup->mem->has_index);
                CHECK(!setup->mem->is_lea_address);
            }
            CHECK(setup->regs.size() == 1);
            if (setup->regs.size() == 1) {
                CHECK(setup->regs[0].gpr == Gpr32::Esi);
                CHECK(setup->regs[0].width_bits == 32);
                CHECK(setup->regs[0].byte_offset == 0);
                CHECK(!setup->regs[0].read && setup->regs[0].write);
            }
            CHECK(setup->flags.read == 0 && setup->flags.written == 0 &&
                  setup->flags.undefined == 0);
        }
    }
    // Positive: mov reg,imm32 setup is also a target setup.
    {
        constexpr guest_ea kEa = 0x70121000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x22, 0x00, 0x00, 0x00,
                             0xBE, 0x34, 0x12, 0x00, 0x00, 0xFF, 0xD6, 0x5D,
                             0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 13u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.target_reg == Reg::ESI);
            CHECK(site.target_reg_abs_source == 0u);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 0x22u);
                CHECK(site.args[0].source_ea == kEa + 3u);
            }
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* setup = find_insn(analysis, kEa + 8u);
        CHECK(setup != nullptr &&
              setup->role == age::engine::codegen::InsnRole::Direct);
    }
    // Negative: the setup writes the pushed target register; the whole cluster
    // is abandoned (the pushed value is not the call-point target value).
    {
        constexpr guest_ea kEa = 0x70122000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x56, 0x8B, 0x35, 0x00, 0x50,
                             0x40, 0x00, 0xFF, 0xD6, 0x5E, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.target_reg == Reg::ESI);
            CHECK(site.target_reg_abs_source == 0x405000u);
            CHECK(site.args.empty());
        }
    }
    // Negative (save ambiguity): an unsaved callee-saved push with a later pop
    // is left to the original Save path when the target setup is skipped.
    {
        constexpr guest_ea kEa = 0x70122800u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x8B, 0x35, 0x00, 0x50,
                             0x40, 0x00, 0xFF, 0xD6, 0x5B, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
        }
        const ValidatedInsn* push_ebx = find_insn(analysis, kEa + 3u);
        CHECK(push_ebx != nullptr &&
              push_ebx->structure == StructuralKind::PushCalleeSaved);
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            CHECK(facts.saved_restored[0].reg == Reg::EBX);
            CHECK(facts.saved_restored[0].save_ea == kEa + 3u);
        }
    }
    // Negative: the setup writes a different register and is not skipped.
    {
        constexpr guest_ea kEa = 0x70123000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x8B, 0x15, 0x00, 0x50, 0x40, 0x00, 0xFF, 0xD6,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.target_reg == Reg::ESI);
            CHECK(site.args.empty());
        }
    }
    // Negative: the setup is not immediately adjacent to the call.
    {
        constexpr guest_ea kEa = 0x70123800u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x8B, 0x35, 0x00, 0x50, 0x40, 0x00, 0x90, 0xFF,
                             0xD6, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
        }
    }
    // Negative: a non-Register call does not use the register target setup.
    {
        constexpr guest_ea kEa = 0x70124000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x68, 0x11, 0x00, 0x00, 0x00,
                             0x8B, 0x35, 0x00, 0x50, 0x40, 0x00, 0xE8, 0x00,
                             0x00, 0x00, 0x00, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.args.empty());
        }
    }
}

// --- narrow known-WinMain constant vtable call shapes ----------------------
void test_known_vtable_call_shapes() {
    auto put_u32 = [](std::vector<u8>& bytes, std::size_t at, u32 value) {
        bytes[at + 0] = static_cast<u8>(value & 0xFFu);
        bytes[at + 1] = static_cast<u8>((value >> 8) & 0xFFu);
        bytes[at + 2] = static_cast<u8>((value >> 16) & 0xFFu);
        bytes[at + 3] = static_cast<u8>((value >> 24) & 0xFFu);
    };
    // Positive Arg: ctor 0x401AA0 return -> ESI -> vtable [esi] slot 0 ->
    // 0x401C60; push 1 is collected across mov ecx,esi and the slot load.
    {
        constexpr guest_ea kEa = 0x70130000u;
        std::vector<u8> code = {
            0x55, 0x8B, 0xEC, 0x56, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x8B,
            0xF0, 0x8B, 0x16, 0x6A, 0x01, 0x8B, 0xCE, 0x8B, 0x02, 0xFF,
            0xD0, 0x5E, 0x8B, 0xE5, 0x5D, 0xC3};
        put_u32(code, 5, 0x00401AA0u - (kEa + 9u));
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 2);
        if (facts.call_sites.size() == 2) {
            const CallSiteFact& ctor = facts.call_sites[0];
            CHECK(ctor.ea == kEa + 4u);
            CHECK(ctor.kind == CallTargetKind::Direct);
            CHECK(ctor.target_ea == 0x00401AA0u);
            const CallSiteFact& site = facts.call_sites[1];
            CHECK(site.ea == kEa + 19u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == 0x00401C60u);
            CHECK(site.target_reg == Reg::NONE);
            CHECK(site.args_across_ecx_setup);
            CHECK(!site.args_across_value_computation);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 1u);
                CHECK(site.args[0].source_ea == kEa + 13u);
                CHECK(site.args[0].stack_off == 0u);
            }
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 13u);
        CHECK(push != nullptr &&
              push->structure == StructuralKind::PushCallArg);
        const ValidatedInsn* vtable_load = find_insn(analysis, kEa + 11u);
        CHECK(vtable_load != nullptr &&
              vtable_load->role == age::engine::codegen::InsnRole::Direct &&
              vtable_load->structure == StructuralKind::None);
        const ValidatedInsn* this_setup = find_insn(analysis, kEa + 15u);
        CHECK(this_setup != nullptr &&
              this_setup->role == age::engine::codegen::InsnRole::Direct &&
              this_setup->structure == StructuralKind::None);
        const ValidatedInsn* slot_load = find_insn(analysis, kEa + 17u);
        CHECK(slot_load != nullptr &&
              slot_load->role == age::engine::codegen::InsnRole::Direct &&
              slot_load->structure == StructuralKind::None);
    }
    // Positive Command: object from [0x55E1BC], slot 0 -> 0x414A90.
    {
        constexpr guest_ea kEa = 0x70131000u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xBC, 0xE1,
                                0x55, 0x00, 0x8B, 0x11, 0x6A, 0x01, 0x8B,
                                0x02, 0xFF, 0xD0, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 15u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == 0x00414A90u);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 1u);
                CHECK(site.args[0].source_ea == kEa + 11u);
            }
        }
    }
    // Positive Reg: Command+0xAA514 vtable slot 1/3/4/5 targets.
    {
        const struct {
            u8 disp;
            guest_ea target;
        } slots[] = {{0x04, 0x004904D0u},
                     {0x0C, 0x00492AB0u},
                     {0x10, 0x00492B00u},
                     {0x14, 0x00492BE0u}};
        for (std::size_t i = 0; i < 4; ++i) {
            constexpr guest_ea kEa = 0x70132000u;
            std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xBC,
                                    0xE1, 0x55, 0x00, 0x81, 0xC1, 0x14,
                                    0xA5, 0x0A, 0x00, 0x8B, 0x11, 0x68,
                                    0x11, 0x22, 0x33, 0x44, 0x8B, 0x42,
                                    0x00, 0xFF, 0xD0, 0x5D, 0xC3};
            code[24] = slots[i].disp;
            FunctionAnalysis analysis;
            Diagnostic diagnostic;
            CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
            const FunctionFacts& facts = analysis.facts;
            CHECK(facts.call_sites.size() == 1);
            if (facts.call_sites.size() == 1) {
                const CallSiteFact& site = facts.call_sites[0];
                CHECK(site.ea == kEa + 25u);
                CHECK(site.kind == CallTargetKind::Direct);
                CHECK(site.target_ea == slots[i].target);
                CHECK(site.args_across_ecx_setup);
                CHECK(site.args.size() == 1);
                if (site.args.size() == 1) {
                    CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                    CHECK(site.args[0].imm == 0x44332211u);
                    CHECK(site.args[0].source_ea == kEa + 17u);
                }
            }
        }
    }
    // Positive Reg variant: the vtable pointer is loaded earlier from
    // [Command+0xAA514] into EDI and the ECX this pair sits between the push
    // and the slot load (current WinMain 0x4BACF6 shape).
    {
        constexpr guest_ea kEa = 0x70132500u;
        std::vector<u8> code = {
            0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xBC, 0xE1, 0x55, 0x00, 0x8B,
            0xB9, 0x14, 0xA5, 0x0A, 0x00, 0x68, 0x11, 0x22, 0x33, 0x44,
            0x8B, 0x0D, 0xBC, 0xE1, 0x55, 0x00, 0x81, 0xC1, 0x14, 0xA5,
            0x0A, 0x00, 0x8B, 0x87, 0x0C, 0x00, 0x00, 0x00, 0xFF, 0xD0,
            0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 38u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == 0x00492AB0u);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 0x44332211u);
                CHECK(site.args[0].source_ea == kEa + 15u);
            }
        }
    }
    // Positive Reg slot-4 variant: the slot load overwrites its own vtable
    // register (`mov edx,[edx+0x10]`, current WinMain 0x4BAC02 shape).
    {
        constexpr guest_ea kEa = 0x70132800u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xBC, 0xE1,
                                0x55, 0x00, 0x81, 0xC1, 0x14, 0xA5, 0x0A,
                                0x00, 0x8B, 0x11, 0x6A, 0x01, 0x8B, 0x52,
                                0x10, 0xFF, 0xD2, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 22u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == 0x00492B00u);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 1u);
                CHECK(site.args[0].source_ea == kEa + 17u);
            }
        }
    }
    // Negative: Arg-like shape whose object is not the ctor return.
    {
        constexpr guest_ea kEa = 0x70133000u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x56, 0xB8, 0x78, 0x56,
                                0x34, 0x12, 0x8B, 0xF0, 0x8B, 0x16, 0x6A,
                                0x01, 0x8B, 0xCE, 0x8B, 0x02, 0xFF, 0xD0,
                                0x5E, 0x8B, 0xE5, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 19u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.target_reg == Reg::EAX);
            CHECK(site.args.empty());
            CHECK(!site.args_across_ecx_setup);
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 13u);
        CHECK(push != nullptr);
    }
    // Negative: correct Arg ctor object but the vtable pointer is loaded from
    // an absolute EA instead of [object].
    {
        constexpr guest_ea kEa = 0x70134000u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x56, 0xE8, 0x00, 0x00,
                                0x00, 0x00, 0x8B, 0xF0, 0x8B, 0x15, 0x70,
                                0xD8, 0x51, 0x00, 0x6A, 0x01, 0x8B, 0xCE,
                                0x8B, 0x02, 0xFF, 0xD0, 0x5E, 0x8B, 0xE5,
                                0x5D, 0xC3};
        put_u32(code, 5, 0x00401AA0u - (kEa + 9u));
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 2);
        if (facts.call_sites.size() == 2) {
            const CallSiteFact& site = facts.call_sites[1];
            CHECK(site.ea == kEa + 23u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
        }
    }
    // Negative: Reg shape with an unconfirmed slot (slot 2 / +8).
    {
        constexpr guest_ea kEa = 0x70135000u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xBC, 0xE1,
                                0x55, 0x00, 0x81, 0xC1, 0x14, 0xA5, 0x0A,
                                0x00, 0x8B, 0x11, 0x68, 0x11, 0x22, 0x33,
                                0x44, 0x8B, 0x42, 0x08, 0xFF, 0xD0, 0x5D,
                                0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 25u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
        }
    }
    // Negative: Command shape using a different global as the object source.
    {
        constexpr guest_ea kEa = 0x70136000u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xC0, 0xE1,
                                0x55, 0x00, 0x8B, 0x11, 0x6A, 0x01, 0x8B,
                                0x02, 0xFF, 0xD0, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 15u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
        }
    }
    // Negative: Reg-looking arithmetic on a non-Command object.
    {
        constexpr guest_ea kEa = 0x70137000u;
        std::vector<u8> code = {0x55, 0x8B, 0xEC, 0xB9, 0x78, 0x56, 0x34,
                                0x12, 0x81, 0xC1, 0x14, 0xA5, 0x0A, 0x00,
                                0x8B, 0x11, 0x68, 0x11, 0x22, 0x33, 0x44,
                                0x8B, 0x42, 0x04, 0xFF, 0xD0, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.call_sites.size() == 1);
        if (facts.call_sites.size() == 1) {
            const CallSiteFact& site = facts.call_sites[0];
            CHECK(site.ea == kEa + 24u);
            CHECK(site.kind == CallTargetKind::Register);
            CHECK(site.args.empty());
        }
    }
}

// --- 8-bit fixed stack-argument read records the 4-byte slot --------------
void test_fixed_byte_stack_arg_read() {
    constexpr guest_ea kEa = 0x70138000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xF6, 0x45, 0x08, 0x01, 0x8B,
                         0xC1, 0x5D, 0xC2, 0x04, 0x00},
                        kEa, &analysis, &diagnostic));
    const FunctionFacts& facts = analysis.facts;
    CHECK(facts.stack_arg_reads.size() == 1);
    if (facts.stack_arg_reads.size() == 1) {
        const auto& read = facts.stack_arg_reads[0];
        CHECK(read.ebp_relative);
        CHECK(read.ebp_disp == 8u);
        CHECK(read.width_bits == 32);
        CHECK(!read.written_before_read);
    }
    bool saw_byte_frame_read = false;
    for (const FrameAccessFact& access : facts.frame_accesses) {
        if (access.source_ea == kEa + 3u) {
            saw_byte_frame_read = true;
            CHECK(access.kind == FrameAccessKind::Read);
            CHECK(access.disp == 8);
            CHECK(access.width_bits == 8);
        }
    }
    CHECK(saw_byte_frame_read);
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

    // Instruction-level classification failure (div) at the exact EA.
    {
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            code_of({0x55, 0x8B, 0xEC, 0xF7, 0xF0, 0x5D, 0xC3}), kEa,
            &sentinel, &diagnostic));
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
    // F2a: a frameless no-stack leaf (mov eax,1; ret) is accepted; instruction
    // 0 is ordinary body code (no prologue seed) and facts are NoStackAccess.
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            code_of({0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}), kEa, &analysis,
            &diagnostic));
        CHECK(analysis.facts.stack_base_model ==
              age::engine::codegen::StackBaseModel::NoStackAccess);
        CHECK(!analysis.facts.frame_unknown);
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes ==
              age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX));
        CHECK(analysis.facts.return_defs ==
              age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX));
        CHECK(analysis.facts.normal_returns.size() == 1);
        CHECK(analysis.facts.prologue_setup_writes.mask() == 0);
        CHECK(analysis.insns.size() == 2);
        if (!analysis.insns.empty()) {
            // mov eax,1 is an ordinary explicit write (not PrologueSetup).
            CHECK(analysis.insns[0].insn.ea == kEa);
        }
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

// F2a frameless no-stack negative guard: push/pop/sub/add esp/EBP-value/EBP
// memory are rejected by the leaf/Frameless grammars with the function-level
// frame_prologue form; ESP-relative memory fails earlier at classification
// with gen.esp_unsupported/gen_instruction. Failure must leave *out untouched.
// The old leaf `call` and `LEA` rejections moved to test_frameless_save_call
// (they are accepted by the restricted Frameless grammar).
void test_frameless_no_stack_guard() {
    constexpr guest_ea kEa = 0x70092000u;
    FunctionAnalysis sentinel;
    sentinel.function_ea = 0xDEADBEEFu;
    const FunctionAnalysis before = sentinel;
    auto expect_fail = [&](std::initializer_list<u8> bytes,
                           const char* expected_code,
                           const char* expected_form,
                           std::optional<guest_ea> expected_insn,
                           const char* label) {
        Diagnostic diagnostic;
        const bool ok = analyze_bytes(bytes, kEa, &sentinel, &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.code == expected_code);
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == expected_form);
        CHECK(diagnostic.fn_ea == kEa);
        CHECK(diagnostic.insn_ea == expected_insn);
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.insns.empty());
        CHECK(sentinel.facts.entry_live_in == before.facts.entry_live_in);
        if (ok || diagnostic.code != expected_code ||
            !diagnostic.form.has_value() ||
            diagnostic.form.value() != expected_form) {
            std::fprintf(stderr,
                         "FAIL %s: code=%s form=%s reason=%s\n", label,
                         diagnostic.code.c_str(),
                         diagnostic.form.has_value()
                             ? diagnostic.form->c_str()
                             : "<none>",
                         diagnostic.reason.c_str());
        }
    };
    // push eax; ret
    expect_fail({0x50, 0xC3}, "gen.form_unsupported", "frame_prologue", kEa,
                "frameless push");
    // pop eax; ret
    expect_fail({0x58, 0xC3}, "gen.form_unsupported", "frame_prologue", kEa,
                "frameless pop");
    // sub esp,4; ret
    expect_fail({0x83, 0xEC, 0x04, 0xC3}, "gen.form_unsupported",
                "frame_prologue", kEa, "frameless sub esp");
    // add esp,4; ret
    expect_fail({0x83, 0xC4, 0x04, 0xC3}, "gen.form_unsupported",
                "frame_prologue", kEa, "frameless add esp");
    // xor eax,ebp; ret (the accepted EBP value use form)
    expect_fail({0x33, 0xC5, 0xC3}, "gen.form_unsupported", "frame_prologue",
                kEa, "frameless EBP value");
    // mov eax,[ebp+8]; ret (EBP-relative memory)
    expect_fail({0x8B, 0x45, 0x08, 0xC3}, "gen.form_unsupported",
                "frame_prologue", kEa, "frameless EBP memory");
    // mov eax,[esp+4]; ret -> classifier rejects ESP-relative memory first.
    expect_fail({0x8B, 0x44, 0x24, 0x04, 0xC3}, "gen.esp_unsupported",
                "gen_instruction", kEa, "frameless ESP memory");
}

// ---------------------------------------------------------------------------
// R2 S2b: EH/GS/node frame structure, prologue seed and unified dataflow.
// ---------------------------------------------------------------------------

struct EhAsm {
    explicit EhAsm(guest_ea base_ea) : base(base_ea) {}
    guest_ea ea() const {
        return static_cast<guest_ea>(
            base + static_cast<guest_ea>(code.size()));
    }
    void emit(std::initializer_list<u8> bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    }
    void le32(u32 value) {
        code.push_back(static_cast<u8>(value & 0xFFu));
        code.push_back(static_cast<u8>((value >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((value >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    }
    void call_rel32(guest_ea target) {
        const guest_ea at = ea();
        emit({0xE8});
        le32(static_cast<u32>(target - (at + 5)));
    }
    void jz_rel8(guest_ea target) {
        const guest_ea at = ea();
        const std::int64_t rel = static_cast<std::int64_t>(target) -
                                 static_cast<std::int64_t>(at + 2);
        emit({0x74, static_cast<u8>(rel & 0xFF)});
    }
    void jmp_rel32(guest_ea target) {
        const guest_ea at = ea();
        emit({0xE9});
        le32(static_cast<u32>(target - (at + 5)));
    }
    guest_ea base = 0;
    std::vector<u8> code;
};

struct MainEhFixture {
    std::vector<u8> code;
    guest_ea entry = 0;
    guest_ea push_minus_one_ea = 0;
    guest_ea push_handler_ea = 0;
    guest_ea fs0_read_ea = 0;
    guest_ea fs0_push_ea = 0;
    guest_ea gs_abs_ea = 0;
    guest_ea gs_store_ea = 0;
    guest_ea save_ebx_ea = 0;
    guest_ea save_esi_ea = 0;
    guest_ea save_edi_ea = 0;
    guest_ea temp_push_ea = 0;
    guest_ea node_lea_ea = 0;
    guest_ea node_fs0_write_ea = 0;
    guest_ea esp_capture_ea = 0;
    guest_ea jz_ea = 0;
    guest_ea local_ecx_read_ea = 0;
    guest_ea local_edx_read_ea = 0;
    guest_ea indexed_write_ea = 0;
    guest_ea indexed_read_ea = 0;
    guest_ea indexed_lea_ea = 0;
    guest_ea body_push_esi_ea = 0;
    guest_ea body_push_ecx_ea = 0;
    guest_ea call_ea = 0;
    guest_ea cleanup_ea = 0;
    guest_ea epilogue_load_ea = 0;
    guest_ea epilogue_fs0_ea = 0;
    guest_ea temp_pop_ea = 0;
    guest_ea mov_esp_ebp_ea = 0;
    guest_ea ret_ea = 0;
    guest_ea end = 0;
};

// WinMain-like standard C++ EH frame: strict prefix, GS cookie triple, three
// save pushes plus one temp push, node lea/fs:[0] registration, an ESP capture
// in the body, all three EBP+index 8-bit/LEA forms, a call with args/cleanup,
// and the node-restore epilogue pair.
MainEhFixture make_main_eh_fixture(bool use_leave_epilogue = false) {
    MainEhFixture f;
    f.entry = 0x700A0000u;
    EhAsm a(f.entry);
    a.emit({0x55});              // push ebp
    a.emit({0x8B, 0xEC});        // mov ebp,esp
    f.push_minus_one_ea = a.ea();
    a.emit({0x6A, 0xFF});        // push -1
    f.push_handler_ea = a.ea();
    a.emit({0x68});
    a.le32(0x00519902u);         // push handler imm
    f.fs0_read_ea = a.ea();
    a.emit({0x64, 0xA1, 0, 0, 0, 0});  // mov eax,fs:[0]
    f.fs0_push_ea = a.ea();
    a.emit({0x50});              // push eax
    a.emit({0x81, 0xEC, 0xC4, 0x03, 0x00, 0x00});  // sub esp,0x3C4
    f.gs_abs_ea = a.ea();
    a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});  // mov eax,[0x559A68]
    a.emit({0x33, 0xC5});                    // xor eax,ebp
    f.gs_store_ea = a.ea();
    a.emit({0x89, 0x45, 0xEC});              // mov [ebp-0x14],eax
    f.save_ebx_ea = a.ea();
    a.emit({0x53});              // push ebx
    f.save_esi_ea = a.ea();
    a.emit({0x56});              // push esi
    f.save_edi_ea = a.ea();
    a.emit({0x57});              // push edi
    f.temp_push_ea = a.ea();
    a.emit({0x50});              // push eax (temp)
    f.node_lea_ea = a.ea();
    a.emit({0x8D, 0x45, 0xF4});  // lea eax,[ebp-0xC]
    f.node_fs0_write_ea = a.ea();
    a.emit({0x64, 0xA3, 0, 0, 0, 0});  // mov fs:[0],eax
    // Body.
    f.esp_capture_ea = a.ea();
    a.emit({0x89, 0x65, 0xF0});  // mov [ebp-0x10],esp
    f.jz_ea = a.ea();
    a.emit({0x74, 0x00});        // jz +0 (flags from the GS xor are defined)
    f.local_ecx_read_ea = a.ea();
    a.emit({0x8B, 0x4D, 0xF4});  // mov ecx,[ebp-0xC]
    f.local_edx_read_ea = a.ea();
    a.emit({0x8B, 0x55, 0xEC});  // mov edx,[ebp-0x14]
    f.indexed_write_ea = a.ea();
    a.emit({0x88, 0x54, 0x8D, 0xF0});  // mov byte [ebp+ecx*4-0x10],dl
    f.indexed_read_ea = a.ea();
    a.emit({0x8A, 0x54, 0x8D, 0xF0});  // mov dl,[ebp+ecx*4-0x10]
    f.indexed_lea_ea = a.ea();
    a.emit({0x8D, 0x74, 0x8D, 0xF0});  // lea esi,[ebp+ecx*4-0x10]
    a.emit({0x33, 0xF6});              // xor esi,esi
    f.body_push_esi_ea = a.ea();
    a.emit({0x56});                    // push esi (body arg, saved reg)
    f.body_push_ecx_ea = a.ea();
    a.emit({0x51});                    // push ecx (last arg)
    f.call_ea = a.ea();
    a.call_rel32(0x700B0000u);         // opaque direct call
    f.cleanup_ea = a.ea();
    a.emit({0x83, 0xC4, 0x08});        // add esp,8
    // Epilogue: node-restore pair, temp pop, callee-saved pops, mov esp,ebp.
    f.epilogue_load_ea = a.ea();
    a.emit({0x8B, 0x4D, 0xF4});        // mov ecx,[ebp-0xC]
    f.epilogue_fs0_ea = a.ea();
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    f.temp_pop_ea = a.ea();
    a.emit({0x59});                    // pop ecx (temp pop)
    a.emit({0x5F});                    // pop edi
    a.emit({0x5E});                    // pop esi
    a.emit({0x5B});                    // pop ebx
    f.mov_esp_ebp_ea = a.ea();
    if (use_leave_epilogue) {
        a.emit({0xC9});                // leave (not an EH epilogue)
    } else {
        a.emit({0x8B, 0xE5});          // mov esp,ebp
        a.emit({0x5D});                // pop ebp
    }
    f.ret_ea = a.ea();
    a.emit({0xC2, 0x10, 0x00});        // ret 0x10
    f.end = a.ea();
    f.code = std::move(a.code);
    return f;
}

struct EhPushCookieOptions {
    bool wrong_push_reg = false;
    bool missing_push = false;
    bool push_before_xor = false;
    bool xor_before_mov = false;
    bool push_ebp = false;
    bool push_imm = false;
    bool duplicate_triple = false;
    bool omit_temp_pop = false;
    bool jump_to_gs_push = false;
};

struct EhPushCookieFixture {
    std::vector<u8> code;
    guest_ea entry = 0;
    guest_ea push_minus_one_ea = 0;
    guest_ea push_handler_ea = 0;
    guest_ea fs0_read_ea = 0;
    guest_ea fs0_push_ea = 0;
    guest_ea save_ebx_ea = 0;
    guest_ea save_esi_ea = 0;
    guest_ea save_edi_ea = 0;
    guest_ea gs_abs_ea = 0;
    guest_ea gs_xor_ea = 0;
    guest_ea gs_push_ea = 0;
    guest_ea duplicate_gs_abs_ea = 0;
    guest_ea node_lea_ea = 0;
    guest_ea node_fs0_write_ea = 0;
    guest_ea jz_ea = 0;
    guest_ea body_ea = 0;
    guest_ea epilogue_load_ea = 0;
    guest_ea epilogue_fs0_ea = 0;
    guest_ea temp_pop_ea = 0;
    guest_ea mov_esp_ebp_ea = 0;
    guest_ea ret_ea = 0;
    guest_ea end = 0;
};

// Standard C++ EH frame whose GS cookie triple ends in `push r` (no GS local
// slot). The cookie stack item is popped by the epilogue's `pop ecx`.
EhPushCookieFixture make_eh_push_cookie_fixture(
    const EhPushCookieOptions& options = {}) {
    EhPushCookieFixture f;
    f.entry = 0x700A9000u;
    EhAsm a(f.entry);
    a.emit({0x55});              // push ebp
    a.emit({0x8B, 0xEC});        // mov ebp,esp
    f.push_minus_one_ea = a.ea();
    a.emit({0x6A, 0xFF});        // push -1
    f.push_handler_ea = a.ea();
    a.emit({0x68});
    a.le32(0x00519902u);         // push handler imm
    f.fs0_read_ea = a.ea();
    a.emit({0x64, 0xA1, 0, 0, 0, 0});  // mov eax,fs:[0]
    f.fs0_push_ea = a.ea();
    a.emit({0x50});              // push eax (old fs0)
    a.emit({0x83, 0xEC, 0x20});  // sub esp,0x20
    f.save_ebx_ea = a.ea();
    a.emit({0x53});              // push ebx
    f.save_esi_ea = a.ea();
    a.emit({0x56});              // push esi
    f.save_edi_ea = a.ea();
    a.emit({0x57});              // push edi
    if (options.xor_before_mov) {
        f.gs_xor_ea = a.ea();
        a.emit({0x33, 0xC5});    // xor eax,ebp (before the absolute read)
        f.gs_abs_ea = a.ea();
        a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});
        f.gs_push_ea = a.ea();
        a.emit({0x50});
    } else if (options.push_before_xor) {
        f.gs_abs_ea = a.ea();
        a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});
        f.gs_push_ea = a.ea();
        a.emit({0x50});          // push eax before xor
        f.gs_xor_ea = a.ea();
        a.emit({0x33, 0xC5});
    } else {
        f.gs_abs_ea = a.ea();
        a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});  // mov eax,[abs32]
        f.gs_xor_ea = a.ea();
        a.emit({0x33, 0xC5});    // xor eax,ebp
        f.gs_push_ea = a.ea();
        if (!options.missing_push) {
            if (options.wrong_push_reg) {
                a.emit({0x51});  // push ecx (wrong register)
            } else if (options.push_ebp) {
                a.emit({0x55});  // push ebp
            } else if (options.push_imm) {
                a.emit({0x6A, 0x00});  // push immediate
            } else {
                a.emit({0x50});  // push eax (GS cookie stack slot)
            }
        }
    }
    if (options.duplicate_triple) {
        f.duplicate_gs_abs_ea = a.ea();
        a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});
        a.emit({0x33, 0xC5});
        a.emit({0x50});
    }
    f.node_lea_ea = a.ea();
    a.emit({0x8D, 0x45, 0xF4});  // lea eax,[ebp-0xC]
    f.node_fs0_write_ea = a.ea();
    a.emit({0x64, 0xA3, 0, 0, 0, 0});  // mov fs:[0],eax
    if (options.jump_to_gs_push) {
        f.jz_ea = a.ea();
        a.jz_rel8(f.gs_push_ea);  // jz back into the GS push prologue slice
    }
    f.body_ea = a.ea();
    a.emit({0xB8, 0x01, 0x00, 0x00, 0x00});  // mov eax,1
    f.epilogue_load_ea = a.ea();
    a.emit({0x8B, 0x4D, 0xF4});  // mov ecx,[ebp-0xC]
    f.epilogue_fs0_ea = a.ea();
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    if (!options.omit_temp_pop) {
        f.temp_pop_ea = a.ea();
        a.emit({0x59});          // pop ecx (GS cookie temp pop)
    }
    a.emit({0x5F});              // pop edi
    a.emit({0x5E});              // pop esi
    a.emit({0x5B});              // pop ebx
    f.mov_esp_ebp_ea = a.ea();
    a.emit({0x8B, 0xE5});        // mov esp,ebp
    a.emit({0x5D});              // pop ebp
    f.ret_ea = a.ea();
    a.emit({0xC3});              // ret
    f.end = a.ea();
    f.code = std::move(a.code);
    return f;
}

const FrameAccessFact* find_frame_access(const FunctionFacts& facts,
                                         guest_ea ea) {
    for (const FrameAccessFact& access : facts.frame_accesses) {
        if (access.source_ea == ea) {
            return &access;
        }
    }
    return nullptr;
}

const LeaFact* find_lea(const FunctionFacts& facts, guest_ea ea) {
    for (const LeaFact& lea : facts.lea_facts) {
        if (lea.site_ea == ea) {
            return &lea;
        }
    }
    return nullptr;
}

void test_eh_frame_structure_and_unified_facts() {
    const MainEhFixture f = make_main_eh_fixture();
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(f.code, f.entry, &analysis, &diagnostic));
    if (!analysis.function_ea || diagnostic.code == "gen.form_unsupported") {
        std::fprintf(stderr,
                     "FAIL EH main fixture analyze: code=%s form=%s "
                     "reason=%s\n",
                     diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
    }
    const FunctionFacts& facts = analysis.facts;

    // EH prologue facts are the structural anchor (no scope/EA/name lookup).
    CHECK(facts.eh_region.has_eh_frame_prologue);
    const EhFramePrologueFacts& prologue = facts.eh_region.prologue;
    CHECK(prologue.push_minus_one_ea == f.push_minus_one_ea);
    CHECK(prologue.push_handler_ea == f.push_handler_ea);
    CHECK(prologue.handler_push_imm == 0x00519902u);
    CHECK(prologue.fs0_read_ea == f.fs0_read_ea);
    CHECK(prologue.fs0_push_ea == f.fs0_push_ea);
    CHECK(prologue.node_lea_ea == f.node_lea_ea);
    CHECK(prologue.node_ebp_disp == -0xC);
    CHECK(prologue.fs0_write_ea == f.node_fs0_write_ea);
    CHECK(prologue.esp_capture_ea == f.esp_capture_ea);
    CHECK(prologue.esp_capture_ebp_disp == -0x10);

    // Prologue seed: push slots (including the fs:[0] registration slot) and
    // the GS cookie store define the local slots; no local read is missing.
    const InsnDefinednessFact* node_read_fact =
        find_fact(analysis, f.local_ecx_read_ea);
    CHECK(node_read_fact != nullptr);
    if (node_read_fact != nullptr) {
        bool found = false;
        for (const auto& access : node_read_fact->local_accesses) {
            if (access.read && access.ebp_disp == -0xC) {
                found = true;
                CHECK(access.missing_mask == 0);
            }
        }
        CHECK(found);
    }
    const InsnDefinednessFact* gs_read_fact =
        find_fact(analysis, f.local_edx_read_ea);
    CHECK(gs_read_fact != nullptr);
    if (gs_read_fact != nullptr) {
        bool found = false;
        for (const auto& access : gs_read_fact->local_accesses) {
            if (access.read && access.ebp_disp == -0x14) {
                found = true;
                CHECK(access.missing_mask == 0);
            }
        }
        CHECK(found);
    }
    // The body jz reads ZF written by the prologue GS xor: flags seed.
    const InsnDefinednessFact* jz_fact = find_fact(analysis, f.jz_ea);
    CHECK(jz_fact != nullptr);
    if (jz_fact != nullptr) {
        CHECK(jz_fact->flags_missing == 0);
    }
    // Prologue setup writes (fs0 read, GS mov/xor, node lea) are tracked as
    // prologue_setup_writes, never as explicit body writes; save-push reads
    // are not entry live-ins and the temp push read (EAX already defined) is
    // defined too.
    CHECK(facts.prologue_setup_writes == RegSet::of(Reg::EAX));
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.saved_restored.size() == 3);
    {
        RegSet saved;
        for (const SavedRestored& item : facts.saved_restored) {
            saved.add(item.reg);
            CHECK(!item.restore_eas.empty());
        }
        CHECK(saved == RegSet::of(Reg::EBX).with(Reg::ESI).with(Reg::EDI));
    }
    // Local slots include the GS cookie slot and the node slot (the node slot
    // is accessed by real body loads; the push seed itself adds no fake access
    // fact).
    bool has_gs_slot = false;
    bool has_node_slot = false;
    for (const LocalSlotFact& slot : facts.local_slots) {
        if (slot.ebp_disp == -0x14 && slot.width_bits == 32) {
            has_gs_slot = true;
        }
        if (slot.ebp_disp == -0xC && slot.width_bits == 32) {
            has_node_slot = true;
        }
    }
    CHECK(has_gs_slot);
    CHECK(has_node_slot);

    // segment_accesses: prologue fs:[0] read + node write are eh_node; the
    // body node-restore epilogue write is accepted but not an EH node setup.
    CHECK(facts.segment_accesses.size() == 3);
    if (facts.segment_accesses.size() == 3) {
        CHECK(facts.segment_accesses[0].site_ea == f.fs0_read_ea);
        CHECK(facts.segment_accesses[0].access ==
              age::engine::codegen::SegmentAccessFact::Access::Read);
        CHECK(facts.segment_accesses[0].eh_node);
        CHECK(facts.segment_accesses[0].reg == Reg::EAX);
        CHECK(facts.segment_accesses[1].site_ea == f.node_fs0_write_ea);
        CHECK(facts.segment_accesses[1].access ==
              age::engine::codegen::SegmentAccessFact::Access::Write);
        CHECK(facts.segment_accesses[1].eh_node);
        CHECK(facts.segment_accesses[2].site_ea == f.epilogue_fs0_ea);
        CHECK(facts.segment_accesses[2].access ==
              age::engine::codegen::SegmentAccessFact::Access::Write);
        CHECK(!facts.segment_accesses[2].eh_node);
    }

    // Call site: adjacent body pushes are args (callee-saved body push is a
    // value/call-arg, not a save), immediate cleanup, fallthrough, clobber.
    CHECK(facts.call_sites.size() == 1);
    if (facts.call_sites.size() == 1) {
        const CallSiteFact& site = facts.call_sites[0];
        CHECK(site.ea == f.call_ea);
        CHECK(site.kind == CallTargetKind::Direct);
        CHECK(site.target_ea == 0x700B0000u);
        CHECK(site.args.size() == 2);
        if (site.args.size() == 2) {
            CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
            CHECK(site.args[0].gpr == Gpr32::Ecx);
            CHECK(site.args[0].source_ea == f.body_push_ecx_ea);
            CHECK(site.args[0].stack_off == 0);
            CHECK(site.args[1].kind == CallArgFact::Kind::Gpr);
            CHECK(site.args[1].gpr == Gpr32::Esi);
            CHECK(site.args[1].source_ea == f.body_push_esi_ea);
            CHECK(site.args[1].stack_off == 4);
        }
        CHECK(site.has_cleanup);
        CHECK(site.cleanup_ea == f.cleanup_ea);
        CHECK(site.cleanup_bytes == 8);
        CHECK(site.fallthrough_ea == f.call_ea + 5u);
        CHECK(site.caller_saved_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        CHECK(!site.in_eh_funclet);
        CHECK(!site.return_consumption_analyzed);
    }
    // Body push of callee-saved ESI is a call argument, not a save: all three
    // prologue saves are still restored and the temp item is the only non-save
    // stack item.
    for (const SavedRestored& item : facts.saved_restored) {
        if (item.reg == Reg::ESI) {
            CHECK(item.save_ea == f.save_esi_ea);
        }
    }

    // exit_writes: explicit non-call body writes only; GS/node setup writes
    // (EAX) and call clobbers (EAX/ECX/EDX) do not enter; saved registers are
    // excluded. EDX has an explicit byte write; ECX has explicit writes.
    CHECK(facts.exit_writes == RegSet::of(Reg::ECX).with(Reg::EDX));
    CHECK(!facts.exit_writes.contains(Reg::EAX));
    CHECK(!facts.exit_writes.contains(Reg::EBX));
    CHECK(!facts.exit_writes.contains(Reg::ESI));
    CHECK(!facts.exit_writes.contains(Reg::EDI));
    // return_defs: must-defined at every normal return, minus saved. Call
    // clobbers contribute; saved restores are excluded.
    CHECK(facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
    CHECK(facts.normal_returns.size() == 1);
    if (facts.normal_returns.size() == 1) {
        CHECK(facts.normal_returns[0].ea == f.ret_ea);
        CHECK(facts.normal_returns[0].ret_imm_bytes == 16);
    }
    // return_outputs: one entry per normal return x six non-frame GPRs. The
    // call clobber is the last writer for EAX/EDX (CallResult), ECX's last
    // writer is the temp-pop explicit write.
    CHECK(facts.return_outputs.size() == 6);
    {
        bool eax_found = false;
        bool ecx_found = false;
        bool edx_found = false;
        for (const ReturnOutputFact& output : facts.return_outputs) {
            if (output.reg == Reg::EAX) {
                eax_found = true;
                CHECK(output.source == ReturnSourceKind::CallResult);
                CHECK(output.source_ea == f.call_ea);
                CHECK(output.fully_defined);
            } else if (output.reg == Reg::ECX) {
                ecx_found = true;
                CHECK(output.source == ReturnSourceKind::Explicit);
                CHECK(output.source_ea == f.temp_pop_ea);
                CHECK(output.fully_defined);
            } else if (output.reg == Reg::EDX) {
                edx_found = true;
                CHECK(output.source == ReturnSourceKind::CallResult);
                CHECK(output.fully_defined);
            }
        }
        CHECK(eax_found);
        CHECK(ecx_found);
        CHECK(edx_found);
    }

    // EBP+index 8-bit write/read/LEA: complete canonical facts, DynamicUnresolved
    // and fail_closed, never folded into fixed slots; the bridge returns false
    // and lists all three as unresolved.
    const FrameAccessFact* idx_write =
        find_frame_access(facts, f.indexed_write_ea);
    CHECK(idx_write != nullptr);
    if (idx_write != nullptr) {
        CHECK(idx_write->kind == FrameAccessKind::Write);
        CHECK(idx_write->base == Reg::EBP);
        CHECK(idx_write->disp == -0x10);
        CHECK(idx_write->has_index);
        CHECK(idx_write->index == Reg::ECX);
        CHECK(idx_write->scale == 4);
        CHECK(idx_write->width_bits == 8);
        CHECK(idx_write->resolution ==
              FrameAccessResolution::DynamicUnresolved);
        CHECK(idx_write->dynamic_address);
        CHECK(idx_write->fail_closed);
        CHECK(!idx_write->has_envelope);
        CHECK(!idx_write->stack_arg);
    }
    const FrameAccessFact* idx_read =
        find_frame_access(facts, f.indexed_read_ea);
    CHECK(idx_read != nullptr);
    if (idx_read != nullptr) {
        CHECK(idx_read->kind == FrameAccessKind::Read);
        CHECK(idx_read->width_bits == 8);
        CHECK(idx_read->has_index);
        CHECK(idx_read->fail_closed);
        CHECK(idx_read->resolution ==
              FrameAccessResolution::DynamicUnresolved);
    }
    const FrameAccessFact* idx_lea =
        find_frame_access(facts, f.indexed_lea_ea);
    CHECK(idx_lea != nullptr);
    if (idx_lea != nullptr) {
        CHECK(idx_lea->kind == FrameAccessKind::AddressFormed);
        CHECK(idx_lea->width_bits == 32);
        CHECK(idx_lea->has_index);
        CHECK(idx_lea->index == Reg::ECX);
        CHECK(idx_lea->scale == 4);
        CHECK(idx_lea->disp == -0x10);
        CHECK(idx_lea->fail_closed);
    }
    // The fixed ESP capture and local accesses are Fixed; the GS store is a
    // fixed local write.
    const FrameAccessFact* capture =
        find_frame_access(facts, f.esp_capture_ea);
    CHECK(capture != nullptr);
    if (capture != nullptr) {
        CHECK(capture->kind == FrameAccessKind::EspCapture);
        CHECK(capture->disp == -0x10);
        CHECK(capture->resolution == FrameAccessResolution::Fixed);
        CHECK(!capture->fail_closed);
    }
    const FrameAccessFact* gs_store =
        find_frame_access(facts, f.gs_store_ea);
    CHECK(gs_store != nullptr);
    if (gs_store != nullptr) {
        CHECK(gs_store->kind == FrameAccessKind::Write);
        CHECK(gs_store->disp == -0x14);
        CHECK(gs_store->width_bits == 32);
        CHECK(gs_store->resolution == FrameAccessResolution::Fixed);
    }
    // LEA facts and EBP-relative aliases (node slot and indexed local).
    const LeaFact* node_lea = find_lea(facts, f.node_lea_ea);
    CHECK(node_lea != nullptr);
    if (node_lea != nullptr) {
        CHECK(node_lea->dst == Reg::EAX);
        CHECK(node_lea->ebp_relative);
        CHECK(node_lea->ebp_disp == -0xC);
        CHECK(!node_lea->has_index);
        CHECK(!node_lea->stack_arg);
    }
    const LeaFact* indexed_lea = find_lea(facts, f.indexed_lea_ea);
    CHECK(indexed_lea != nullptr);
    if (indexed_lea != nullptr) {
        CHECK(indexed_lea->dst == Reg::ESI);
        CHECK(indexed_lea->ebp_relative);
        CHECK(indexed_lea->has_index);
        CHECK(indexed_lea->index == Reg::ECX);
        CHECK(indexed_lea->scale == 4);
        CHECK(indexed_lea->disp == -0x10);
        CHECK(!indexed_lea->stack_arg);
    }
    CHECK(facts.frame_local_aliases.size() == 2);
    CHECK(facts.lea_facts.size() == 2);
    // Call-target memory and general/absolute memory facts stay separate.
    CHECK(facts.memory_reads.size() == 1);
    CHECK(facts.memory_reads.size() == 1 &&
          facts.memory_reads[0].ea == f.gs_abs_ea);
    CHECK(facts.memory_writes.empty());

    // Bridge: fixed facts convert; all indexed facts are unresolved.
    std::vector<age::engine::threads::FrameAccessFact> converted;
    std::vector<FrameAccessFact> unresolved;
    CHECK(!age::engine::codegen::frame_plan_accesses_from_facts(
        facts, &converted, &unresolved));
    CHECK(unresolved.size() == 3);
    for (const FrameAccessFact& fact : unresolved) {
        CHECK(fact.has_index);
        CHECK(fact.fail_closed);
    }
    for (const age::engine::threads::FrameAccessFact& fact : converted) {
        CHECK(fact.site_ea != f.indexed_write_ea);
        CHECK(fact.site_ea != f.indexed_read_ea);
        CHECK(fact.site_ea != f.indexed_lea_ea);
    }

    // Structural roles: registration push -1 is Structural/None; save pushes
    // are PushCalleeSaved; the temp push is Structural/None; the body push is
    // PushCallArg; the call is CallDirect.
    const ValidatedInsn* push_minus_one = find_insn(analysis, f.push_minus_one_ea);
    CHECK(push_minus_one != nullptr);
    if (push_minus_one != nullptr) {
        CHECK(push_minus_one->structure == StructuralKind::None);
    }
    const ValidatedInsn* save_ebx = find_insn(analysis, f.save_ebx_ea);
    CHECK(save_ebx != nullptr);
    if (save_ebx != nullptr) {
        CHECK(save_ebx->structure == StructuralKind::PushCalleeSaved);
    }
    const ValidatedInsn* temp_push = find_insn(analysis, f.temp_push_ea);
    CHECK(temp_push != nullptr);
    if (temp_push != nullptr) {
        CHECK(temp_push->structure == StructuralKind::None);
    }
    const ValidatedInsn* body_push = find_insn(analysis, f.body_push_esi_ea);
    CHECK(body_push != nullptr);
    if (body_push != nullptr) {
        CHECK(body_push->structure == StructuralKind::PushCallArg);
    }
    const ValidatedInsn* call_insn = find_insn(analysis, f.call_ea);
    CHECK(call_insn != nullptr);
    if (call_insn != nullptr) {
        CHECK(call_insn->structure == StructuralKind::CallDirect);
    }
    // Every CFG instruction has exactly one definedness fact (prologue too).
    CHECK(facts.insn_definedness.size() == analysis.insns.size());
    for (std::size_t i = 0; i < facts.insn_definedness.size(); ++i) {
        CHECK(facts.insn_definedness[i].ea == analysis.insns[i].insn.ea);
    }
    CHECK(analysis.insns.size() == analysis.cfg.insns.size());
    // Flags aggregates include the prologue (GS xor writes, sub/call undef).
    CHECK((facts.flags_written & kFlagZf) != 0);
    CHECK((facts.flags_undefined & kFlagZf) != 0);
}

// Standard EBP `leave` epilogue: accepted as the single epilogue instruction
// (not an EBP/ESP register effect); every other frame form, epilogue order,
// unrestored save and non-ret continuation stays fail-closed.
void test_leave_epilogue_standard_frame() {
    // Basic positive: push ebp; mov ebp,esp; mov eax,[ebp+8]; leave; ret.
    {
        constexpr guest_ea kEa = 0x700AC000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC9, 0xC3},
                            kEa, &analysis, &diagnostic));
        const ValidatedInsn* leave = find_insn(analysis, kEa + 6u);
        CHECK(leave != nullptr);
        if (leave != nullptr) {
            CHECK(leave->insn.op == Op::Leave);
            CHECK(leave->role == age::engine::codegen::InsnRole::Structural);
            CHECK(leave->structure == StructuralKind::Leave);
            CHECK(leave->regs.empty());
            CHECK(!leave->is_push);
            CHECK(!leave->is_pop);
            CHECK(!leave->mem.has_value());
            CHECK(leave->flags.read == 0);
            CHECK(leave->flags.written == 0);
            CHECK(leave->flags.undefined == 0);
            CHECK(leave->insn.flow ==
                  age::engine::codegen::FlowClass::None);
        }
        CHECK(analysis.facts.normal_returns.size() == 1);
        if (analysis.facts.normal_returns.size() == 1) {
            CHECK(analysis.facts.normal_returns[0].ea == kEa + 7u);
        }
        CHECK(analysis.facts.stack_base_model ==
              age::engine::codegen::StackBaseModel::EbpFrame);
        CHECK(!analysis.facts.frame_unknown);
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(analysis.facts.return_defs == RegSet::of(Reg::EAX));
    }
    // Positive with callee-saved restore and local allocation before leave:
    // push ebp; mov ebp,esp; push ebx; sub esp,8; mov eax,[ebp+8]; pop ebx;
    // leave; ret.
    {
        constexpr guest_ea kEa = 0x700AC100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x83, 0xEC, 0x08, 0x8B,
                             0x45, 0x08, 0x5B, 0xC9, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(analysis.facts.saved_restored.size() == 1);
        if (analysis.facts.saved_restored.size() == 1) {
            const SavedRestored& saved = analysis.facts.saved_restored[0];
            CHECK(saved.reg == Reg::EBX);
            CHECK(saved.save_ea == kEa + 3u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 10u);
            }
        }
        CHECK(analysis.facts.normal_returns.size() == 1);
        if (analysis.facts.normal_returns.size() == 1) {
            CHECK(analysis.facts.normal_returns[0].ea == kEa + 12u);
        }
        CHECK(analysis.facts.entry_live_in.mask() == 0);
    }
    // Positive ret imm: leave; ret 8 keeps the existing cleanup contract.
    {
        constexpr guest_ea kEa = 0x700AC200u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xC9, 0xC2, 0x08, 0x00}, kEa,
                            &analysis, &diagnostic));
        CHECK(analysis.facts.normal_returns.size() == 1);
        if (analysis.facts.normal_returns.size() == 1) {
            CHECK(analysis.facts.normal_returns[0].ea == kEa + 4u);
            CHECK(analysis.facts.normal_returns[0].ret_imm_bytes == 8);
        }
    }
    // Negative: frameless/leaf leave fails closed at the leave EA.
    expect_analyze_failure({0xB8, 0x01, 0x00, 0x00, 0x00, 0xC9, 0xC3},
                           0x700AC300u, "gen.form_unsupported", 0x700AC305u,
                           "frame_epilogue", "frameless leave");
    expect_analyze_failure({0xC9, 0xC3}, 0x700AC400u,
                           "gen.form_unsupported", 0x700AC400u,
                           "frame_epilogue", "leaf leave");
    // Negative: leave with an unrestored callee-saved save.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x53, 0xC9, 0xC3},
                           0x700AC500u, "gen.form_unsupported", 0x700AC504u,
                           "frame_epilogue", "leave with unrestored save");
    // Negative: leave after mov esp,ebp or pop ebp (duplicate epilogue).
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x8B, 0xE5, 0xC9, 0xC3},
                           0x700AC600u, "gen.form_unsupported", 0x700AC605u,
                           "frame_epilogue", "leave after mov esp,ebp");
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x5D, 0xC9, 0xC3},
                           0x700AC700u, "gen.form_unsupported", 0x700AC704u,
                           "frame_epilogue", "leave after pop ebp");
    // Negative: only ret may follow leave.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0xC9, 0xB8, 0x01, 0x00, 0x00,
                            0x00, 0xC3},
                           0x700AC800u, "gen.form_unsupported", 0x700AC804u,
                           "frame_epilogue", "leave followed by non-ret");
    // Negative: leave without ret is not silently accepted (this shape fails
    // earlier at the CFG terminator because leave is not a control transfer).
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0xC9}, 0x700AC900u,
                           "gen.form_unsupported", 0x700AC903u,
                           "gen_terminator", "leave without ret");
    // Negative: an EH frame does not accept leave as its epilogue.
    {
        const MainEhFixture f = make_main_eh_fixture(true);
        expect_analyze_failure(f.code, f.entry, "gen.form_unsupported",
                               f.mov_esp_ebp_ea, "eh_frame_epilogue",
                               "leave in EH frame");
    }
}

// Function-entry MSVC hotpatch nop (`mov edi,edi`, 2 bytes, no prefixes)
// before the standard EBP prologue: the prefix carries no EDI effects and only
// the exact entry form is recognized (no other self-move, register, width,
// prefix, repeated prefix instruction, EH/frameless frame, or body self-move).
void test_hotpatch_entry_standard_frame() {
    // Positive: mov edi,edi; push ebp; mov ebp,esp; mov eax,[ebp+8]; leave; ret.
    {
        constexpr guest_ea kEa = 0x700AD000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                             0xC9, 0xC3},
                            kEa, &analysis, &diagnostic));
        const ValidatedInsn* prefix = find_insn(analysis, kEa);
        CHECK(prefix != nullptr);
        if (prefix != nullptr) {
            CHECK(prefix->insn.op == Op::Mov);
            CHECK(prefix->insn.length == 2);
            CHECK(prefix->role == age::engine::codegen::InsnRole::Direct);
            CHECK(prefix->structure == StructuralKind::None);
            CHECK(prefix->regs.empty());
            CHECK(prefix->is_hotpatch_nop);
            CHECK(!prefix->is_lea_esp_noop);
            CHECK(!prefix->is_push);
            CHECK(!prefix->mem.has_value());
            CHECK(prefix->flags.read == 0);
            CHECK(prefix->flags.written == 0);
            CHECK(prefix->flags.undefined == 0);
            CHECK(prefix->insn.flow == age::engine::codegen::FlowClass::None);
        }
        const ValidatedInsn* push = find_insn(analysis, kEa + 2u);
        CHECK(push != nullptr);
        if (push != nullptr) {
            CHECK(push->role == age::engine::codegen::InsnRole::Structural);
            CHECK(push->structure == StructuralKind::PushEbp);
        }
        const ValidatedInsn* frame = find_insn(analysis, kEa + 3u);
        CHECK(frame != nullptr);
        if (frame != nullptr) {
            CHECK(frame->role == age::engine::codegen::InsnRole::Structural);
            CHECK(frame->structure == StructuralKind::SetFrameBase);
        }
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(!facts.entry_live_in.contains(Reg::EDI));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(!facts.exit_writes.contains(Reg::EDI));
        CHECK(facts.prologue_setup_writes.mask() == 0);
        CHECK(facts.stack_base_model ==
              age::engine::codegen::StackBaseModel::EbpFrame);
        CHECK(!facts.frame_unknown);
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kEa + 9u);
        }
    }
    // Positive: the equivalent 2-byte `89 FF` decoded form is accepted too.
    {
        constexpr guest_ea kEa = 0x700AD100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x89, 0xFF, 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                             0xC9, 0xC3},
                            kEa, &analysis, &diagnostic));
        const ValidatedInsn* prefix = find_insn(analysis, kEa);
        CHECK(prefix != nullptr);
        if (prefix != nullptr) {
            CHECK(prefix->is_hotpatch_nop);
            CHECK(prefix->regs.empty());
            CHECK(prefix->structure == StructuralKind::None);
        }
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(!analysis.facts.exit_writes.contains(Reg::EDI));
    }
    // Negative: another self-move at the entry is not a hotpatch prefix.
    expect_analyze_failure({0x89, 0xC0, 0x55, 0x8B, 0xEC, 0x5D, 0xC3},
                           0x700AD200u, "gen.form_unsupported", 0x700AD202u,
                           "frame_prologue", "entry mov eax,eax");
    // Negative: the prefix must be followed by the standard EBP prologue.
    expect_analyze_failure({0x8B, 0xFF, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3},
                           0x700AD300u, "gen.form_unsupported", 0x700AD300u,
                           "frame_prologue", "hotpatch without EBP prologue");
    // Negative: operand-size / rep / repeated legacy prefixes fail at the
    // classifier with gen_instruction.
    expect_analyze_failure({0x66, 0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D, 0xC3},
                           0x700AD400u, "gen.form_unsupported", 0x700AD400u,
                           "gen_instruction", "16-bit hotpatch prefix");
    expect_analyze_failure({0xF3, 0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D, 0xC3},
                           0x700AD500u, "gen.form_unsupported", 0x700AD500u,
                           "gen_instruction", "rep hotpatch prefix");
    expect_analyze_failure({0x66, 0x66, 0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D,
                            0xC3},
                           0x700AD600u, "gen.form_unsupported", 0x700AD600u,
                           "gen_instruction", "duplicate legacy prefix");
    // Negative: a second `mov edi,edi` instruction after the entry is not a
    // prefix; the entry prefix fails closed at its own EA.
    expect_analyze_failure({0x8B, 0xFF, 0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D,
                            0xC3},
                           0x700AD700u, "gen.form_unsupported", 0x700AD700u,
                           "frame_prologue", "repeated hotpatch prefix");
    // Negative: EH frame behind the hotpatch prefix is not accepted.
    expect_analyze_failure({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68,
                            0x02, 0x19, 0x51, 0x00, 0x64, 0xA1, 0x00, 0x00,
                            0x00, 0x00, 0x50, 0x83, 0xEC, 0x20, 0x8D, 0x45,
                            0xF4, 0x64, 0xA3, 0x00, 0x00, 0x00, 0x00, 0x8B,
                            0xE5, 0x5D, 0xC3},
                           0x700AD800u, "gen.form_unsupported", 0x700AD800u,
                           "frame_prologue", "hotpatch EH frame");
    // Body self-move is NOT generalized: EDI is a real read/write there.
    {
        constexpr guest_ea kEa = 0x700AD900u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0xFF, 0x5D, 0xC3}, kEa,
                            &analysis, &diagnostic));
        const ValidatedInsn* body = find_insn(analysis, kEa + 3u);
        CHECK(body != nullptr);
        if (body != nullptr) {
            CHECK(!body->is_hotpatch_nop);
            CHECK(body->regs.size() == 2);
            CHECK(body->role == age::engine::codegen::InsnRole::Direct);
        }
        CHECK(analysis.facts.entry_live_in.contains(Reg::EDI));
        CHECK(analysis.facts.exit_writes.contains(Reg::EDI));
    }
}

// Prologue setup-only write is a must-defined return source but never an
// exit_write; a plain-EBP frame stays accepted by the unified analyzer.
void test_eh_setup_return_source_and_plain_ebp() {
    // Minimal EH frame without GS/body writes: EAX's last writer is the node
    // lea (PrologueSetup), so it is fully defined at the return and contributes
    // to return_defs but not to exit_writes.
    {
        constexpr guest_ea kEa = 0x700A1000u;
        EhAsm a(kEa);
        a.emit({0x55, 0x8B, 0xEC});
        a.emit({0x6A, 0xFF});
        a.emit({0x68});
        a.le32(0x00519902u);
        a.emit({0x64, 0xA1, 0, 0, 0, 0});
        a.emit({0x50});
        a.emit({0x83, 0xEC, 0x20});
        const guest_ea node_lea_ea = a.ea();
        a.emit({0x8D, 0x45, 0xF4});
        a.emit({0x64, 0xA3, 0, 0, 0, 0});
        const guest_ea body_read_ea = a.ea();
        a.emit({0x8B, 0x4D, 0xF4});
        const guest_ea ep_load_ea = a.ea();
        a.emit({0x8B, 0x4D, 0xF4});
        a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});
        a.emit({0x8B, 0xE5, 0x5D, 0xC3});
        const guest_ea end = a.ea();
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(a.code, kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.eh_region.has_eh_frame_prologue);
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.exit_writes == RegSet::of(Reg::ECX));
        CHECK(facts.return_defs == RegSet::of(Reg::EAX).with(Reg::ECX));
        CHECK(facts.prologue_setup_writes == RegSet::of(Reg::EAX));
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == end - 1u);
            CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
        }
        bool eax_found = false;
        for (const ReturnOutputFact& output : facts.return_outputs) {
            if (output.reg == Reg::EAX) {
                eax_found = true;
                CHECK(output.source == ReturnSourceKind::PrologueSetup);
                CHECK(output.source_ea == node_lea_ea);
                CHECK(output.fully_defined);
            }
        }
        CHECK(eax_found);
        const InsnDefinednessFact* read_fact = find_fact(analysis, body_read_ea);
        CHECK(read_fact != nullptr);
        if (read_fact != nullptr) {
            bool found = false;
            for (const auto& access : read_fact->local_accesses) {
                if (access.read && access.ebp_disp == -0xC) {
                    found = true;
                    CHECK(access.missing_mask == 0);
                }
            }
            CHECK(found);
        }
        (void)ep_load_ea;
    }
    // Plain standard-EBP frame: unified positive, no EH segment/setup facts.
    {
        constexpr guest_ea kEa = 0x700A2000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        CHECK(diagnostic.code.empty());
        CHECK(!analysis.facts.eh_region.has_eh_frame_prologue);
        CHECK(analysis.facts.eh_region.prologue.push_minus_one_ea == 0);
        CHECK(analysis.facts.eh_region.prologue.node_lea_ea == 0);
        CHECK(analysis.facts.segment_accesses.empty());
        CHECK(analysis.facts.prologue_setup_writes.mask() == 0);
        CHECK(analysis.facts.saved_restored.empty());
    }
}

// Temp pushes read their register as an ordinary value use (entry live-in when
// undefined), unlike save pushes whose structural read is excluded.
void test_eh_temp_push_live_in() {
    constexpr guest_ea kEa = 0x700A3000u;
    EhAsm a(kEa);
    a.emit({0x55, 0x8B, 0xEC});
    a.emit({0x6A, 0xFF});
    a.emit({0x68});
    a.le32(0x00519902u);
    a.emit({0x64, 0xA1, 0, 0, 0, 0});
    a.emit({0x50});
    a.emit({0x51});  // push ecx (temp; ECX is not defined by the prologue)
    a.emit({0x8D, 0x45, 0xF4});
    a.emit({0x64, 0xA3, 0, 0, 0, 0});
    a.emit({0x59});  // pop ecx (temp pop)
    a.emit({0x8B, 0xE5, 0x5D, 0xC3});
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(a.code, kEa, &analysis, &diagnostic));
    CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(analysis.facts.saved_restored.empty());
    CHECK(analysis.facts.exit_writes == RegSet::of(Reg::ECX));
    CHECK(analysis.facts.return_defs ==
          RegSet::of(Reg::EAX).with(Reg::ECX));
}

// GS/local seeds: an unseeded local read stays a missing local fact and
// generation validation rejects it; the seeded GS slot stays missing==0.
void test_eh_gs_local_seed() {
    constexpr guest_ea kEa = 0x700A4000u;
    EhAsm a(kEa);
    a.emit({0x55, 0x8B, 0xEC});
    a.emit({0x6A, 0xFF});
    a.emit({0x68});
    a.le32(0x00519902u);
    a.emit({0x64, 0xA1, 0, 0, 0, 0});
    a.emit({0x50});
    a.emit({0x83, 0xEC, 0x20});
    a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});
    a.emit({0x33, 0xC5});
    a.emit({0x89, 0x45, 0xEC});  // mov [ebp-0x14],eax (GS seed)
    a.emit({0x8D, 0x45, 0xF4});
    a.emit({0x64, 0xA3, 0, 0, 0, 0});
    const guest_ea gs_read_ea = a.ea();
    a.emit({0x8B, 0x55, 0xEC});  // mov edx,[ebp-0x14] -> missing 0
    const guest_ea bad_read_ea = a.ea();
    a.emit({0x8B, 0x4D, 0xE8});  // mov ecx,[ebp-0x18] -> missing 0xF
    a.emit({0x8B, 0x4D, 0xF4});
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});
    a.emit({0x8B, 0xE5, 0x5D, 0xC3});
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(a.code, kEa, &analysis, &diagnostic));
    const InsnDefinednessFact* gs_read_fact =
        find_fact(analysis, gs_read_ea);
    CHECK(gs_read_fact != nullptr);
    if (gs_read_fact != nullptr) {
        CHECK(!has_local_read_missing(gs_read_fact, -0x14, 0x0F));
        bool found = false;
        for (const auto& access : gs_read_fact->local_accesses) {
            if (access.read && access.ebp_disp == -0x14) {
                found = true;
                CHECK(access.missing_mask == 0);
            }
        }
        CHECK(found);
    }
    const InsnDefinednessFact* bad_fact = find_fact(analysis, bad_read_ea);
    CHECK(has_local_read_missing(bad_fact, -0x18, 0x0F));
    GenerationValidationInputs inputs;
    GenerationValidationFailure failure;
    CHECK(!age::engine::codegen::validate_generation_inputs(
        analysis, inputs, &failure));
    CHECK(failure.kind ==
          GenerationValidationFailureKind::LocalReadBeforeWrite);
    CHECK(failure.insn_ea == bad_read_ea);
    CHECK(failure.local_disp == -0x18);
    CHECK(failure.missing_mask == 0x0F);
}

// EH body fs:[0] outside the prologue/node registration and its node-restore
// epilogue pair fails closed with the named frame_body_fs0 form.
void test_eh_body_fs0_policy() {
    // Body fs:[0] read (not a node operation).
    {
        constexpr guest_ea kEa = 0x700A5000u;
        EhAsm a(kEa);
        a.emit({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68});
        a.le32(0x00519902u);
        a.emit({0x64, 0xA1, 0, 0, 0, 0, 0x50});
        a.emit({0x8D, 0x45, 0xF4});
        a.emit({0x64, 0xA3, 0, 0, 0, 0});
        const guest_ea bad_fs0_ea = a.ea();
        a.emit({0x64, 0xA1, 0, 0, 0, 0});  // mov eax,fs:[0] in body
        a.emit({0x8B, 0xE5, 0x5D, 0xC3});
        expect_analyze_failure(a.code, kEa, "gen.form_unsupported",
                               bad_fs0_ea, "frame_body_fs0",
                               "EH body fs0 read");
    }
    // Body fs:[0] write without the node-slot load pair.
    {
        constexpr guest_ea kEa = 0x700A6000u;
        EhAsm a(kEa);
        a.emit({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68});
        a.le32(0x00519902u);
        a.emit({0x64, 0xA1, 0, 0, 0, 0, 0x50});
        a.emit({0x8D, 0x45, 0xF4});
        a.emit({0x64, 0xA3, 0, 0, 0, 0});
        a.emit({0xB8, 0x01, 0x00, 0x00, 0x00});
        const guest_ea bad_fs0_ea = a.ea();
        a.emit({0x64, 0xA3, 0, 0, 0, 0});  // mov fs:[0],eax without pair
        a.emit({0x8B, 0xE5, 0x5D, 0xC3});
        expect_analyze_failure(a.code, kEa, "gen.form_unsupported",
                               bad_fs0_ea, "frame_body_fs0",
                               "EH body fs0 write without node pair");
    }
}

// EH structure fail-closed: non-sequential control flow into the prologue
// setup region fails at the branching instruction (eh_frame_prologue), and a
// malformed GS triple fails at the offending instruction; *out is untouched.
void test_eh_structure_fail_closed() {
    // jz back into push -1 (setup start).
    {
        constexpr guest_ea kEa = 0x700A7000u;
        EhAsm a(kEa);
        a.emit({0x55, 0x8B, 0xEC});
        const guest_ea push_minus_one_ea = a.ea();
        a.emit({0x6A, 0xFF, 0x68});
        a.le32(0x00519902u);
        a.emit({0x64, 0xA1, 0, 0, 0, 0, 0x50});
        a.emit({0x8D, 0x45, 0xF4});
        a.emit({0x64, 0xA3, 0, 0, 0, 0});
        const guest_ea jz_ea = a.ea();
        a.jz_rel8(push_minus_one_ea);
        a.emit({0x8B, 0xE5, 0x5D, 0xC3});
        FunctionAnalysis sentinel;
        sentinel.function_ea = 0xDEADBEEFu;
        sentinel.normal_ranges.push_back(
            CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
        sentinel.facts.exit_writes = RegSet::of(Reg::EDI);
        const FunctionAnalysis before = sentinel;
        Diagnostic diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(a.code), kEa, &sentinel, &diagnostic));
        CHECK(diagnostic.code == "gen.form_unsupported");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "eh_frame_prologue");
        CHECK(diagnostic.fn_ea == kEa);
        CHECK(diagnostic.insn_ea.has_value() &&
              diagnostic.insn_ea.value() == jz_ea);
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.normal_ranges == before.normal_ranges);
        CHECK(sentinel.facts.exit_writes == before.facts.exit_writes);
        CHECK(sentinel.facts.call_sites.empty());
    }
    // jz into the node lea at the end of the setup prefix.
    {
        constexpr guest_ea kEa = 0x700A7100u;
        EhAsm a(kEa);
        a.emit({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68});
        a.le32(0x00519902u);
        a.emit({0x64, 0xA1, 0, 0, 0, 0, 0x50});
        const guest_ea node_lea_ea = a.ea();
        a.emit({0x8D, 0x45, 0xF4});
        a.emit({0x64, 0xA3, 0, 0, 0, 0});
        const guest_ea jz_ea = a.ea();
        a.jz_rel8(node_lea_ea);
        a.emit({0x8B, 0xE5, 0x5D, 0xC3});
        expect_analyze_failure(a.code, kEa, "gen.form_unsupported", jz_ea,
                               "eh_frame_prologue",
                               "EH jz into node lea setup");
    }
    // Malformed GS triple: mov r,[abs] not followed by xor r,ebp.
    {
        constexpr guest_ea kEa = 0x700A7200u;
        EhAsm a(kEa);
        a.emit({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68});
        a.le32(0x00519902u);
        a.emit({0x64, 0xA1, 0, 0, 0, 0, 0x50});
        a.emit({0x83, 0xEC, 0x10});
        const guest_ea gs_abs_ea = a.ea();
        a.emit({0xA1, 0x68, 0x9A, 0x55, 0x00});  // mov eax,[abs]
        a.emit({0x90});                           // nop (not xor eax,ebp)
        a.emit({0x89, 0x45, 0xEC});
        a.emit({0x8D, 0x45, 0xF4});
        a.emit({0x64, 0xA3, 0, 0, 0, 0});
        a.emit({0x8B, 0xE5, 0x5D, 0xC3});
        expect_analyze_failure(a.code, kEa, "gen.form_unsupported", gs_abs_ea,
                               "eh_frame_prologue",
                               "EH malformed GS cookie triple");
    }
}

// GS cookie triple with a `push r` third instruction: the analyzer accepts the
// prologue, records the push as a Temp prologue item (not a callee-saved
// save), and keeps the GS cookie out of EBP local slots. Malformed triples and
// epilogue/CFG mismatches stay fail-closed at their exact EAs.
void test_eh_push_cookie_triple() {
    const EhPushCookieFixture f = make_eh_push_cookie_fixture();
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool ok = analyze_bytes(f.code, f.entry, &analysis, &diagnostic);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL EH push-cookie positive: code=%s form=%s reason=%s\n",
                     diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
    } else {
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.eh_region.has_eh_frame_prologue);
        const EhFramePrologueFacts& prologue = facts.eh_region.prologue;
        CHECK(prologue.push_minus_one_ea == f.push_minus_one_ea);
        CHECK(prologue.push_handler_ea == f.push_handler_ea);
        CHECK(prologue.handler_push_imm == 0x00519902u);
        CHECK(prologue.fs0_read_ea == f.fs0_read_ea);
        CHECK(prologue.fs0_push_ea == f.fs0_push_ea);
        CHECK(prologue.node_lea_ea == f.node_lea_ea);
        CHECK(prologue.node_ebp_disp == -0xC);
        CHECK(prologue.fs0_write_ea == f.node_fs0_write_ea);

        RegSet saved;
        for (const SavedRestored& item : facts.saved_restored) {
            saved.add(item.reg);
            CHECK(!item.restore_eas.empty());
        }
        CHECK(saved == RegSet::of(Reg::EBX).with(Reg::ESI).with(Reg::EDI));
        CHECK(!facts.entry_live_in.contains(Reg::EAX));
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.prologue_setup_writes.contains(Reg::EAX));
        CHECK(facts.exit_writes.contains(Reg::EAX));

        const InsnDefinednessFact* push_fact =
            find_fact(analysis, f.gs_push_ea);
        CHECK(push_fact != nullptr);
        bool saw_eax_read = false;
        if (push_fact != nullptr) {
            for (const auto& read : push_fact->gpr_reads) {
                if (read.reg == Reg::EAX) {
                    saw_eax_read = true;
                    CHECK(read.missing_mask == 0);
                }
            }
        }
        CHECK(saw_eax_read);

        bool has_gs_local_slot = false;
        for (const LocalSlotFact& slot : facts.local_slots) {
            if (slot.ebp_disp == -0x14) {
                has_gs_local_slot = true;
            }
        }
        CHECK(!has_gs_local_slot);

        CHECK(facts.segment_accesses.size() == 3);
        if (facts.segment_accesses.size() == 3) {
            CHECK(facts.segment_accesses[0].site_ea == f.fs0_read_ea);
            CHECK(facts.segment_accesses[0].access ==
                  SegmentAccessFact::Access::Read);
            CHECK(facts.segment_accesses[0].eh_node);
            CHECK(facts.segment_accesses[1].site_ea == f.node_fs0_write_ea);
            CHECK(facts.segment_accesses[1].access ==
                  SegmentAccessFact::Access::Write);
            CHECK(facts.segment_accesses[1].eh_node);
            CHECK(facts.segment_accesses[2].site_ea == f.epilogue_fs0_ea);
            CHECK(facts.segment_accesses[2].access ==
                  SegmentAccessFact::Access::Write);
            CHECK(!facts.segment_accesses[2].eh_node);
        }
    }

    // Wrong push register: push ecx while the XOR register is EAX.
    {
        EhPushCookieOptions options;
        options.wrong_push_reg = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(bad.code, bad.entry, "gen.form_unsupported",
                               bad.gs_abs_ea, "eh_frame_prologue",
                               "EH GS push wrong register",
                               "malformed GS cookie setup triple");
    }
    // Missing third instruction.
    {
        EhPushCookieOptions options;
        options.missing_push = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(bad.code, bad.entry, "gen.form_unsupported",
                               bad.gs_abs_ea, "eh_frame_prologue",
                               "EH GS push missing",
                               "malformed GS cookie setup triple");
    }
    // Wrong order: mov; push; xor.
    {
        EhPushCookieOptions options;
        options.push_before_xor = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(bad.code, bad.entry, "gen.form_unsupported",
                               bad.gs_abs_ea, "eh_frame_prologue",
                               "EH GS push before xor",
                               "malformed GS cookie setup triple");
    }
    // Wrong order: xor; mov; push fails at the xor as a non-setup operation.
    {
        EhPushCookieOptions options;
        options.xor_before_mov = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(
            bad.code, bad.entry, "gen.form_unsupported", bad.gs_xor_ea,
            "eh_frame_prologue", "EH GS xor before mov",
            "instruction is not a standard C++ EH frame-setup operation");
    }
    // push ebp and push imm are not accepted as the GS third instruction.
    {
        EhPushCookieOptions options;
        options.push_ebp = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(bad.code, bad.entry, "gen.form_unsupported",
                               bad.gs_abs_ea, "eh_frame_prologue",
                               "EH GS push ebp",
                               "malformed GS cookie setup triple");
    }
    {
        EhPushCookieOptions options;
        options.push_imm = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(bad.code, bad.entry, "gen.form_unsupported",
                               bad.gs_abs_ea, "eh_frame_prologue",
                               "EH GS push imm",
                               "malformed GS cookie setup triple");
    }
    // A second GS triple fails at its own mov (gs_seen).
    {
        EhPushCookieOptions options;
        options.duplicate_triple = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(bad.code, bad.entry, "gen.form_unsupported",
                               bad.duplicate_gs_abs_ea, "eh_frame_prologue",
                               "EH duplicate GS push triple",
                               "more than one GS cookie setup triple");
    }
    // Omitting the epilogue temp pop leaves the GS push on the save stack.
    {
        EhPushCookieOptions options;
        options.omit_temp_pop = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(
            bad.code, bad.entry, "gen.form_unsupported", bad.mov_esp_ebp_ea,
            "eh_frame_epilogue", "EH GS push without temp pop",
            "mov esp,ebp appears before all prologue save/temp items are "
            "restored");
    }
    // A body jz entering the GS push prologue slice fails at the branch.
    {
        EhPushCookieOptions options;
        options.jump_to_gs_push = true;
        const EhPushCookieFixture bad = make_eh_push_cookie_fixture(options);
        expect_analyze_failure(
            bad.code, bad.entry, "gen.form_unsupported", bad.jz_ea,
            "eh_frame_prologue", "EH jz into GS push",
            "control flow enters the function prologue region");
    }
}

// EH multi-range windows/exclusions: the gap (handler ret) is excluded from
// both the authoritative-normal and the complement-derived paths; eh_region
// mirrors the actual windows and normalized exclusions.
void test_eh_multi_range_windows() {
    constexpr guest_ea kEa = 0x700A8000u;
    EhAsm a(kEa);
    a.emit({0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68});
    a.le32(0x00519902u);
    a.emit({0x64, 0xA1, 0, 0, 0, 0, 0x50});
    a.emit({0x83, 0xEC, 0x20});
    a.emit({0x8D, 0x45, 0xF4});
    a.emit({0x64, 0xA3, 0, 0, 0, 0});
    a.emit({0x8B, 0x4D, 0xF4});  // mov ecx,[ebp-0xC]
    a.emit({0xEB, 0x06});        // jmp over 6-byte handler
    const guest_ea handler_begin = a.ea();
    a.emit({0xB8, 0x7C, 0xB5, 0x4B, 0x00});  // handler mov eax,imm32
    a.emit({0xC3});                          // handler ret (in the gap)
    const guest_ea handler_end = a.ea();
    a.emit({0x8B, 0x4D, 0xF4});  // mov ecx,[ebp-0xC]
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    a.emit({0x8B, 0xE5, 0x5D});
    const guest_ea ret_ea = a.ea();
    a.emit({0xC2, 0x10, 0x00});
    const guest_ea end = a.ea();
    const std::vector<CodeRange> ranges = {
        CodeRange{kEa, handler_begin, 0, RangeRole::NormalBody},
        CodeRange{handler_end, end, 0, RangeRole::NormalBody}};
    const std::vector<EhFactsExclusion> exclusions = {
        EhFactsExclusion{handler_begin, handler_end,
                         EhFactsExclusionKind::Handler}};
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        FunctionAnalysisOptions options;
        options.normal_ranges =
            std::span<const CodeRange>(ranges.data(), ranges.size());
        options.non_normal_ranges = std::span<const EhFactsExclusion>(
            exclusions.data(), exclusions.size());
        CHECK(age::engine::codegen::analyze_function(
            std::span<const u8>(a.code), kEa, options, &analysis,
            &diagnostic));
        CHECK(analysis.function_ea == kEa);
        CHECK(analysis.normal_ranges == ranges);
        CHECK(analysis.excluded_ranges.size() == 1);
        if (analysis.excluded_ranges.size() == 1) {
            CHECK(analysis.excluded_ranges[0].begin == handler_begin);
            CHECK(analysis.excluded_ranges[0].end == handler_end);
            CHECK(analysis.excluded_ranges[0].kind ==
                  EhFactsExclusionKind::Handler);
        }
        CHECK(analysis.facts.eh_region.normal_code_windows == ranges);
        CHECK(analysis.facts.eh_region.excluded_ranges.size() ==
              analysis.excluded_ranges.size());
        if (analysis.facts.eh_region.excluded_ranges.size() ==
                analysis.excluded_ranges.size() &&
            analysis.excluded_ranges.size() == 1) {
            CHECK(analysis.facts.eh_region.excluded_ranges[0].begin ==
                  analysis.excluded_ranges[0].begin);
            CHECK(analysis.facts.eh_region.excluded_ranges[0].end ==
                  analysis.excluded_ranges[0].end);
            CHECK(analysis.facts.eh_region.excluded_ranges[0].kind ==
                  analysis.excluded_ranges[0].kind);
        }
        CHECK(analysis.facts.eh_region.has_eh_frame_prologue);
        CHECK(analysis.facts.normal_returns.size() == 1);
        if (analysis.facts.normal_returns.size() == 1) {
            CHECK(analysis.facts.normal_returns[0].ea == ret_ea);
        }
        CHECK(find_insn(analysis, handler_begin) == nullptr);
    }
    {
        // normal_ranges empty: derive the complement from the exclusions.
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        FunctionAnalysisOptions options;
        options.non_normal_ranges = std::span<const EhFactsExclusion>(
            exclusions.data(), exclusions.size());
        CHECK(age::engine::codegen::analyze_function(
            std::span<const u8>(a.code), kEa, options, &analysis,
            &diagnostic));
        CHECK(analysis.normal_ranges == ranges);
        CHECK(analysis.excluded_ranges.size() == 1);
        CHECK(analysis.facts.eh_region.normal_code_windows == ranges);
        CHECK(analysis.facts.normal_returns.size() == 1);
        CHECK(find_insn(analysis, handler_begin) == nullptr);
    }
}

// --- unique frontend window helper + failure diagnostics --------------------
void test_frontend_window_helper() {
    // Multi-window success: the shared window helper normalizes the same
    // windows as analyze_function.
    {
        constexpr guest_ea kEa = 0x70096000u;
        const std::array<u8, 9> code = {0x55, 0x8B, 0xEC, 0xEB, 0x02,
                                        0x90, 0x90, 0x5D, 0xC3};
        const std::array<EhFactsExclusion, 1> exclusions = {
            EhFactsExclusion{kEa + 5u, kEa + 7u,
                             EhFactsExclusionKind::Handler}};
        FunctionAnalysisOptions options;
        options.non_normal_ranges =
            std::span<const EhFactsExclusion>(exclusions.data(),
                                              exclusions.size());
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &analysis, &diagnostic));
        FrontendWindowResult windows;
        Diagnostic window_diagnostic;
        CHECK(age::engine::codegen::normalize_frontend_windows(
            std::span<const u8>(code), kEa, options, &windows,
            &window_diagnostic));
        CHECK(windows.normal_windows == analysis.normal_ranges);
        CHECK(windows.excluded_ranges.size() ==
              analysis.excluded_ranges.size());
        for (std::size_t i = 0;
             i < windows.excluded_ranges.size() &&
             i < analysis.excluded_ranges.size();
             ++i) {
            CHECK(windows.excluded_ranges[i].begin ==
                  analysis.excluded_ranges[i].begin);
            CHECK(windows.excluded_ranges[i].end ==
                  analysis.excluded_ranges[i].end);
            CHECK(windows.excluded_ranges[i].kind ==
                  analysis.excluded_ranges[i].kind);
        }
        // A window-helper failure produces the same structured diagnostic and
        // leaves its output untouched.
        FunctionAnalysisOptions empty_options;
        FrontendWindowResult bad_windows;
        bad_windows.normal_windows.push_back(
            CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
        Diagnostic bad_diagnostic;
        CHECK(!age::engine::codegen::normalize_frontend_windows(
            std::span<const u8>(code), kEa, empty_options, &bad_windows,
            &bad_diagnostic));
        CHECK(bad_diagnostic.code == "gen.layout_mismatch");
        CHECK(bad_diagnostic.form.has_value() &&
              bad_diagnostic.form.value() == "gen_function_range");
        CHECK(!bad_diagnostic.insn_ea.has_value());
        CHECK(bad_windows.normal_windows.size() == 1);
        // The helper repeats the function_ea precondition for M3b-2 callers.
        FrontendWindowResult zero_windows;
        zero_windows.normal_windows.push_back(
            CodeRange{0x1111u, 0x2222u, 3, RangeRole::NormalBody});
        Diagnostic zero_diagnostic;
        CHECK(!age::engine::codegen::normalize_frontend_windows(
            std::span<const u8>(code), 0u, options, &zero_windows,
            &zero_diagnostic));
        CHECK(zero_diagnostic.code == "gen.form_unsupported");
        CHECK(zero_diagnostic.form.has_value() &&
              zero_diagnostic.form.value() == "function_ea");
        CHECK(zero_windows.normal_windows.size() == 1);
    }
    // Compatibility overloads; the empty contiguous code precheck stays a
    // decode-stage failure.
    {
        constexpr guest_ea kEa = 0x70096800u;
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        const std::array<CodeRange, 1> normal = {
            CodeRange{kEa, kEa + 5u, 0, RangeRole::NormalBody}};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa,
            std::span<const CodeRange>(normal.data(), normal.size()),
            &analysis, &diagnostic));
        CHECK(analysis.function_ea == kEa);
        CHECK(analysis.normal_ranges ==
              std::vector<CodeRange>(normal.begin(), normal.end()));
        CHECK(analysis.insns.size() == 4);
        const std::vector<u8> empty;
        FunctionAnalysis empty_analysis;
        Diagnostic empty_diagnostic;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(empty.data(), empty.size()), kEa,
            &empty_analysis, &empty_diagnostic));
        CHECK(empty_diagnostic.code == "gen.decode_error");
        CHECK(empty_diagnostic.form.has_value() &&
              empty_diagnostic.form.value() == "decode_error");
        CHECK(!empty_diagnostic.insn_ea.has_value());
    }
    // API precondition failures (out == nullptr / function_ea == 0) keep the
    // legacy diagnostics.
    {
        constexpr guest_ea kEa = 0x70096c00u;
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        // out == nullptr
        {
            Diagnostic diagnostic;
            CHECK(!age::engine::codegen::analyze_function(
                std::span<const u8>(code), kEa,
                static_cast<FunctionAnalysis*>(nullptr), &diagnostic));
            CHECK(diagnostic.code == "gen.form_unsupported");
            CHECK(diagnostic.form.has_value() &&
                  diagnostic.form.value() == "function_analysis");
        }
        // function_ea == 0
        {
            FunctionAnalysis analysis;
            Diagnostic diagnostic;
            CHECK(!age::engine::codegen::analyze_function(
                std::span<const u8>(code), 0u, &analysis, &diagnostic));
            CHECK(diagnostic.code == "gen.form_unsupported");
            CHECK(diagnostic.form.has_value() &&
                  diagnostic.form.value() == "function_ea");
        }
    }
    // Window-stage failure keeps the legacy structured diagnostic.
    {
        constexpr guest_ea kEa = 0x70097000u;
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        FunctionAnalysisOptions options;
        CHECK(!age::engine::codegen::analyze_function(
            std::span<const u8>(code), kEa, options, &analysis, &diagnostic));
        CHECK(diagnostic.code == "gen.layout_mismatch");
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == "gen_function_range");
    }
    // Decode/classify/cfg/structure/dataflow failures: structured code and
    // failure EA are recorded.
    {
        constexpr guest_ea kEa = 0x70098000u;
        auto expect_analysis_failure =
            [&](std::initializer_list<u8> bytes, const char* code,
                std::optional<guest_ea> failure_ea) {
                FunctionAnalysis analysis;
                Diagnostic diagnostic;
                CHECK(!age::engine::codegen::analyze_function(
                    code_of(bytes), kEa, &analysis, &diagnostic));
                CHECK(diagnostic.code == code);
                CHECK(diagnostic.insn_ea == failure_ea);
            };
        // Decode: truncated instruction inside the function hull.
        expect_analysis_failure({0x55, 0x8B, 0xEC, 0xB8, 0x2A, 0x00},
                                "gen.decode_error", kEa + 3u);
        // Classify: `div eax` is outside the shared union table.
        expect_analysis_failure({0x55, 0x8B, 0xEC, 0xF7, 0xF0, 0x5D, 0xC3},
                                "gen.form_unsupported", kEa + 3u);
        // CFG: indirect-memory jmp is outside the table (direct and
        // indirect-register tail jmps are accepted).
        expect_analysis_failure({0x55, 0x8B, 0xEC, 0xFF, 0x20},
                                "gen.form_unsupported", kEa + 3u);
        // Structure: frameless push is rejected by the structure stage.
        expect_analysis_failure({0x50, 0xC3}, "gen.form_unsupported", kEa);
        // Dataflow: code after pop ebp is not the epilogue ret.
        expect_analysis_failure(
            {0x55, 0x8B, 0xEC, 0x5D, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3},
            "gen.form_unsupported", kEa + 4u);
        // Dataflow prologue seed: the same callee-saved register saved twice
        // fails at the second push ebx.
        expect_analysis_failure(
            {0x55, 0x8B, 0xEC, 0x53, 0x53, 0x5B, 0x5D, 0xC3},
            "gen.form_unsupported", kEa + 4u);
    }
}

// --- MUL / SETcc / NEG / SHL / REP STOSD classifier forms -------------------
void test_mul_setcc_neg_shl_stosd_forms() {
    const auto has_effect = [](const ValidatedInsn* insn, Gpr32 gpr, u8 width,
                               u8 offset, bool read, bool write) {
        if (insn == nullptr) {
            return false;
        }
        for (const auto& effect : insn->regs) {
            if (effect.gpr == gpr && effect.width_bits == width &&
                effect.byte_offset == offset && effect.read == read &&
                effect.write == write) {
                return true;
            }
        }
        return false;
    };

    {
        // push ebp; mov ebp,esp; mov eax,1; mov edx,2; mul edx; seto cl;
        // pop ebp; ret
        constexpr guest_ea kEa = 0x70003000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
             0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90, 0xC1, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const ValidatedInsn* mul = find_insn(analysis, kEa + 13u);
        CHECK(mul != nullptr);
        if (mul != nullptr) {
            CHECK(mul->insn.op == Op::Mul);
            CHECK(mul->insn.cond == age::engine::codegen::Cond::None);
            CHECK(mul->insn.branch == age::engine::codegen::BranchKind::None);
            CHECK(mul->insn.flow == age::engine::codegen::FlowClass::None);
            CHECK(mul->role == age::engine::codegen::InsnRole::Direct);
            // EDX:EAX = EAX * EDX: EAX/EDX read, then EAX/EDX written.
            CHECK(has_effect(mul, Gpr32::Eax, 32, 0, true, false));
            CHECK(has_effect(mul, Gpr32::Edx, 32, 0, true, false));
            CHECK(has_effect(mul, Gpr32::Eax, 32, 0, false, true));
            CHECK(has_effect(mul, Gpr32::Edx, 32, 0, false, true));
            CHECK(mul->flags.written == (kFlagCf | kFlagOf));
            CHECK((mul->flags.undefined & (kFlagZf | kFlagSf)) ==
                  (kFlagZf | kFlagSf));
            CHECK(mul->flags.read == 0);
        }
        const ValidatedInsn* seto = find_insn(analysis, kEa + 15u);
        CHECK(seto != nullptr);
        if (seto != nullptr) {
            CHECK(seto->insn.op == Op::Setcc);
            CHECK(seto->insn.cond == age::engine::codegen::Cond::O);
            CHECK(seto->insn.branch == age::engine::codegen::BranchKind::None);
            CHECK(!seto->insn.branch_target.has_value());
            CHECK(seto->insn.flow == age::engine::codegen::FlowClass::None);
            CHECK(seto->flags.read == kFlagOf);
            CHECK(seto->flags.written == 0);
            CHECK(seto->flags.undefined == 0);
            CHECK(seto->regs.size() == 1);
            CHECK(has_effect(seto, Gpr32::Ecx, 8, 0, false, true));
        }
        const InsnDefinednessFact* seto_fact = find_fact(analysis, kEa + 15u);
        CHECK(seto_fact != nullptr);
        if (seto_fact != nullptr) {
            CHECK(seto_fact->flags_missing == 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }

    {
        // push ebp; mov ebp,esp; mov ecx,3; mov eax,1; mov edx,2; mul edx;
        // seto cl; neg ecx; shl eax,10h; mov edi,0x100; mov ecx,4;
        // rep stosd; pop ebp; ret
        constexpr guest_ea kEa = 0x70004000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB9, 0x03, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00,
             0x00, 0x00, 0xBA, 0x02, 0x00, 0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90,
             0xC1, 0xF7, 0xD9, 0xC1, 0xE0, 0x10, 0xBF, 0x00, 0x01, 0x00, 0x00,
             0xB9, 0x04, 0x00, 0x00, 0x00, 0xF3, 0xAB, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const ValidatedInsn* neg = find_insn(analysis, kEa + 23u);
        CHECK(neg != nullptr);
        if (neg != nullptr) {
            CHECK(neg->insn.op == Op::Neg);
            CHECK(has_effect(neg, Gpr32::Ecx, 32, 0, true, true));
            CHECK(neg->flags.read == 0);
            CHECK(neg->flags.written ==
                  (kFlagCf | kFlagZf | kFlagSf | kFlagOf));
            CHECK(neg->flags.undefined == 0);
        }
        const ValidatedInsn* shl = find_insn(analysis, kEa + 25u);
        CHECK(shl != nullptr);
        if (shl != nullptr) {
            CHECK(shl->insn.op == Op::Shl);
            CHECK(has_effect(shl, Gpr32::Eax, 32, 0, true, true));
            CHECK(shl->flags.read == 0);
            CHECK(shl->flags.written == (kFlagCf | kFlagZf));
            CHECK(shl->flags.undefined == (kFlagSf | kFlagOf));
        }
        const ValidatedInsn* stosd = find_insn(analysis, kEa + 38u);
        CHECK(stosd != nullptr);
        if (stosd != nullptr) {
            CHECK(stosd->insn.op == Op::Stosd);
            CHECK(stosd->insn.rep == 0xF3);
            CHECK(stosd->role == age::engine::codegen::InsnRole::Direct);
            CHECK(stosd->regs.size() == 5);
            CHECK(has_effect(stosd, Gpr32::Eax, 32, 0, true, false));
            CHECK(has_effect(stosd, Gpr32::Ecx, 32, 0, true, false));
            CHECK(has_effect(stosd, Gpr32::Edi, 32, 0, true, false));
            CHECK(has_effect(stosd, Gpr32::Ecx, 32, 0, false, true));
            CHECK(has_effect(stosd, Gpr32::Edi, 32, 0, false, true));
            CHECK(stosd->flags.read == 0);
            CHECK(stosd->flags.written == 0);
            CHECK(stosd->flags.undefined == 0);
            CHECK(stosd->mem.has_value());
            if (stosd->mem.has_value()) {
                CHECK(stosd->mem->kind == ValidatedMemKind::General);
                CHECK(stosd->mem->width_bits == 32);
                CHECK(stosd->mem->has_base);
                CHECK(stosd->mem->base == Gpr32::Edi);
                CHECK(!stosd->mem->has_index);
                CHECK(stosd->mem->disp == 0);
                CHECK(stosd->mem->write);
                CHECK(!stosd->mem->read);
            }
        }
        // The synthetic single [EDI] write is recorded as a general memory
        // write fact with the stosd EA.
        bool saw_stosd_write = false;
        for (const MemoryWrite& write : analysis.facts.memory_writes) {
            if (write.ea == kEa + 38u && write.base == Reg::EDI &&
                write.width_bits == 32 && !write.has_index && write.disp == 0) {
                saw_stosd_write = true;
            }
        }
        CHECK(saw_stosd_write);
    }

    {
        // Bare `seto cl` has no flag definition: analysis succeeds, generation
        // validation reports OF read before write.
        constexpr guest_ea kEa = 0x70005000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x0F, 0x90, 0xC1, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 3u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagOf) != 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 3u);
        CHECK((failure.flags_missing & kFlagOf) != 0);
    }

    {
        // `mul edx; jz` reads an undefined ZF (Mul defines only CF/OF).
        constexpr guest_ea kEa = 0x70006000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
             0x00, 0x00, 0xF7, 0xE2, 0x74, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 15u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagZf) != 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!age::engine::codegen::validate_generation_inputs(
            analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 15u);
        CHECK((failure.flags_missing & kFlagZf) != 0);
    }

    // Unsupported forms remain rejected (fail closed).
    {
        constexpr guest_ea kEa = 0x70007000u;
        expect_analyze_failure({0x55, 0x8B, 0xEC, 0xF7, 0xEA, 0x5D, 0xC3},
                               kEa, "gen.op_unclassified", kEa + 3u,
                               "gen_instruction", "imul edx");
        expect_analyze_failure({0x55, 0x8B, 0xEC, 0xF7, 0xF2, 0x5D, 0xC3},
                               kEa, "gen.form_unsupported", kEa + 3u,
                               "gen_instruction", "div edx");
        expect_analyze_failure({0x55, 0x8B, 0xEC, 0xF7, 0x21, 0x5D, 0xC3},
                               kEa, "gen.form_unsupported", kEa + 3u,
                               "gen_instruction", "mul [ecx]");
        expect_analyze_failure({0x55, 0x8B, 0xEC, 0x0F, 0x90, 0x00, 0x5D, 0xC3},
                               kEa, "gen.form_unsupported", kEa + 3u,
                               "gen_instruction", "seto [eax]");
    }
}

// REP STOSD stores EAX, so the value read must contribute an EAX read fact.
// A function with no prior EAX write therefore has EAX in entry_live_in.
void test_stosd_eax_source_read() {
    constexpr guest_ea kEa = 0x70008000u;
    // push ebp; mov ebp,esp; mov ecx,4; mov edi,0x100; rep stosd;
    // pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0xB9, 0x04, 0x00, 0x00, 0x00, 0xBF, 0x00, 0x01,
         0x00, 0x00, 0xF3, 0xAB, 0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    CHECK(analysis.facts.entry_live_in.contains(Reg::EAX));
    const ValidatedInsn* stosd = find_insn(analysis, kEa + 13u);
    CHECK(stosd != nullptr);
    if (stosd != nullptr) {
        CHECK(stosd->insn.op == Op::Stosd);
        CHECK(stosd->regs.size() == 5);
        CHECK(has_reg_effect(stosd, Gpr32::Eax, true, false));
        CHECK(!has_reg_effect(stosd, Gpr32::Eax, false, true));
        CHECK(has_reg_effect(stosd, Gpr32::Ecx, true, false));
        CHECK(has_reg_effect(stosd, Gpr32::Ecx, false, true));
        CHECK(has_reg_effect(stosd, Gpr32::Edi, true, false));
        CHECK(has_reg_effect(stosd, Gpr32::Edi, false, true));
    }
    const InsnDefinednessFact* fact = find_fact(analysis, kEa + 13u);
    CHECK(has_gpr_read_missing(fact, Reg::EAX, 0x0F));
}

}  // namespace

// Static callee-saved save/restore check is path-aware: a save with no
// restore may be omitted from the facts only when its block cannot reach any
// normal return. Saves that can reach a normal return still fail closed.
void test_body_save_reachability() {
    auto expect_fn_failure = [&](std::initializer_list<u8> bytes, guest_ea ea,
                                 const char* form, const char* reason_part,
                                 const char* label) {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        if (analyze_bytes(bytes, ea, &analysis, &diagnostic)) {
            std::fprintf(stderr,
                         "FAIL %s: analysis was accepted; expected %s\n",
                         label, form);
            ++g_failures;
            return;
        }
        if (diagnostic.code != "gen.form_unsupported" ||
            diagnostic.insn_ea.has_value() || diagnostic.fn_ea != ea ||
            !diagnostic.form.has_value() || *diagnostic.form != form ||
            diagnostic.reason.find(reason_part) == std::string::npos) {
            std::fprintf(stderr,
                         "FAIL %s: code=%s insn_ea=%s form=%s reason=%s\n",
                         label, diagnostic.code.c_str(),
                         diagnostic.insn_ea.has_value() ? "set" : "<none>",
                         diagnostic.form.has_value()
                             ? diagnostic.form->c_str()
                             : "<none>",
                         diagnostic.reason.c_str());
            ++g_failures;
            return;
        }
    };

    // A.1 Body save only on the path to a terminal (noreturn) call: no
    // restore site exists, but the save cannot reach the normal return.
    {
        constexpr guest_ea kEa = 0x700AE000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x02, 0x5D, 0xC3, 0x57, 0x90,
                             0xE8, 0x00, 0x00, 0x00, 0x00},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.saved_restored.empty());
        CHECK(!facts.exit_writes.contains(Reg::EDI));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(facts.entry_live_in.mask() == 0);
        CHECK(facts.normal_returns.size() == 1);
        if (facts.normal_returns.size() == 1) {
            CHECK(facts.normal_returns[0].ea == kEa + 13u);
        }
    }
    // A.2 Prologue EBX save with restore plus an unreachable-from-return body
    // ESI save: only the restored EBX is kept.
    {
        constexpr guest_ea kEa = 0x700AE100u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0xB8, 0x01, 0x00, 0x00,
                             0x00, 0x85, 0xC0, 0x74, 0x03, 0x5B, 0x5D, 0xC3,
                             0x56, 0x90, 0xE8, 0x00, 0x00, 0x00, 0x00},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            const SavedRestored& saved = facts.saved_restored[0];
            CHECK(saved.reg == Reg::EBX);
            CHECK(saved.save_ea == kEa + 3u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 13u);
            }
        }
        for (const SavedRestored& saved : facts.saved_restored) {
            CHECK(!saved.restore_eas.empty());
            CHECK(saved.reg != Reg::ESI);
        }
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
    }
    // A.3 Body/prologue save on the normal-return path with no restore keeps
    // failing in the per-return epilogue dataflow checks.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x57, 0x90, 0x5D, 0xC3},
                           0x700AE200u, "gen.form_unsupported", 0x700AE205u,
                           "frame_epilogue", "pop ebp with unrestored save");
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x57, 0x90, 0xC9, 0xC3},
                           0x700AE300u, "gen.form_unsupported", 0x700AE305u,
                           "frame_epilogue", "leave with unrestored body save");
    // A.4 Prologue save with no restore still fails at pop ebp.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0x53, 0x5D, 0xC3},
                           0x700AE400u, "gen.form_unsupported", 0x700AE404u,
                           "frame_epilogue", "prologue save never restored");
    // A.5 Body save reaching a tail-jump normal return with no restore must
    // still be rejected by the static check (cannot be relaxed by role).
    expect_fn_failure({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x57,
                       0x90, 0xE9, 0xF6, 0x00, 0x00, 0x00},
                      0x700AE500u, "frame_epilogue", "saved at 0x700ae508",
                      "body save reaches tail-jump return");
    // A.6 Prologue save reaching a tail-jump normal return with no restore.
    expect_fn_failure({0x55, 0x8B, 0xEC, 0x53, 0xB8, 0x01, 0x00, 0x00, 0x00,
                       0xE9, 0xF6, 0x00, 0x00, 0x00},
                      0x700AE600u, "frame_epilogue", "saved at 0x700ae603",
                      "prologue save reaches tail-jump return");
    // A.7 Join where both paths have the same save/restore state succeeds.
    {
        constexpr guest_ea kEa = 0x700AE700u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                             0x85, 0xC0, 0x74, 0x04, 0x57, 0x5F, 0xEB, 0x01,
                             0x90, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const FunctionFacts& facts = analysis.facts;
        CHECK(facts.saved_restored.size() == 1);
        if (facts.saved_restored.size() == 1) {
            const SavedRestored& saved = facts.saved_restored[0];
            CHECK(saved.reg == Reg::EDI);
            CHECK(saved.save_ea == kEa + 12u);
            CHECK(saved.restore_eas.size() == 1);
            if (saved.restore_eas.size() == 1) {
                CHECK(saved.restore_eas[0] == kEa + 13u);
            }
        }
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
    }
    // A.8 Join where one path saved and the other did not still fails
    // cfg_join on the save_stack mismatch. The no-save fallthrough path is
    // scheduled first (and completes through the epilogue); the save path then
    // joins with a different save_stack.
    expect_fn_failure({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x85,
                       0xC0, 0x74, 0x03, 0x90, 0xEB, 0x04, 0x57, 0xEB, 0x00,
                       0x90, 0x5D, 0xC3},
                      0x700AE800u, "cfg_join", "0x700ae813",
                      "join save_stack mismatch");
    // The same join with the save on the first-scheduled path fails closed in
    // the per-return epilogue check before the merge is reached.
    expect_analyze_failure({0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0x85, 0xC0, 0x74, 0x03, 0x57, 0xEB, 0x01, 0x90,
                            0x5D, 0xC3},
                           0x700AE900u, "gen.form_unsupported", 0x700AE910u,
                           "frame_epilogue",
                           "join save_stack mismatch at epilogue");
}

// Restricted frameless frame: entry callee-saved saves, call setup/cleanup,
// call-arg push across an LEA value computation, general LEAs and general
// 8-bit reads. Leaf-only negatives still fail closed; old leaf `call` and `LEA`
// negatives are positive Frameless cases here.
void test_frameless_save_call() {
    constexpr guest_ea kEa = 0x70094000u;
    constexpr guest_ea kTarget = 0x70095000u;
    auto expect_fail = [&](std::initializer_list<u8> bytes,
                           const char* expected_form,
                           std::optional<guest_ea> expected_insn,
                           const char* label,
                           const char* expected_code = "gen.form_unsupported") {
        FunctionAnalysis sentinel;
        sentinel.function_ea = 0xDEADBEEFu;
        const FunctionAnalysis before = sentinel;
        Diagnostic diagnostic;
        const bool ok = analyze_bytes(bytes, kEa, &sentinel, &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.code == expected_code);
        CHECK(diagnostic.form.has_value() &&
              diagnostic.form.value() == expected_form);
        CHECK(diagnostic.fn_ea == kEa);
        CHECK(diagnostic.insn_ea == expected_insn);
        CHECK(sentinel.function_ea == before.function_ea);
        CHECK(sentinel.insns.empty());
        CHECK(sentinel.facts.entry_live_in == before.facts.entry_live_in);
        if (ok || diagnostic.code != expected_code ||
            !diagnostic.form.has_value() ||
            diagnostic.form.value() != expected_form) {
            std::fprintf(stderr,
                         "FAIL %s: code=%s form=%s reason=%s\n", label,
                         diagnostic.code.c_str(),
                         diagnostic.form.has_value()
                             ? diagnostic.form->c_str()
                             : "<none>",
                         diagnostic.reason.c_str());
        }
    };

    // Positive: exact frameless save/call shape.
    {
        EhAsm a(kEa);
        const guest_ea push_esi_save_ea = a.ea();
        a.emit({0x56});              // push esi (entry save)
        const guest_ea push_edi_save_ea = a.ea();
        a.emit({0x57});              // push edi (entry save)
        const guest_ea mov_edi_ecx_ea = a.ea();
        a.emit({0x8B, 0xF9});        // mov edi,ecx
        const guest_ea lea_esi_ea = a.ea();
        a.emit({0x8D, 0x77, 0x10});  // lea esi,[edi+10h]
        const guest_ea push_esi_arg_ea = a.ea();
        a.emit({0x56});              // push esi (call arg, not a second save)
        const guest_ea push_imm_ea = a.ea();
        a.emit({0x6A, 0x04});        // push 4
        const guest_ea call_ea = a.ea();
        a.call_rel32(kTarget);       // call synthetic target
        const guest_ea cleanup_ea = a.ea();
        a.emit({0x83, 0xC4, 0x08});  // add esp,8
        const guest_ea pop_edi_ea = a.ea();
        a.emit({0x5F});              // pop edi
        const guest_ea pop_esi_ea = a.ea();
        a.emit({0x5E});              // pop esi
        const guest_ea ret_ea = a.ea();
        a.emit({0xC3});              // ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(a.code, kEa, &analysis, &diagnostic));
        if (!analysis.insns.empty()) {
            const FunctionFacts& facts = analysis.facts;
            CHECK(facts.stack_base_model ==
                  age::engine::codegen::StackBaseModel::NoStackAccess);
            CHECK(!facts.frame_unknown);
            CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
            CHECK(facts.stack_arg_reads.empty());
            CHECK(facts.local_slots.empty());
            CHECK(facts.frame_accesses.empty());
            CHECK(facts.lea_facts.size() == 1);
            if (facts.lea_facts.size() == 1) {
                CHECK(facts.lea_facts[0].site_ea == lea_esi_ea);
                CHECK(!facts.lea_facts[0].ebp_relative);
                CHECK(facts.lea_facts[0].base == Reg::EDI);
                CHECK(facts.lea_facts[0].dst == Reg::ESI);
            }
            CHECK(facts.saved_restored.size() == 2);
            bool saw_esi = false;
            bool saw_edi = false;
            for (const SavedRestored& item : facts.saved_restored) {
                if (item.reg == Reg::ESI) {
                    saw_esi = true;
                    CHECK(item.save_ea == push_esi_save_ea);
                    CHECK(item.restore_eas.size() == 1);
                    if (item.restore_eas.size() == 1) {
                        CHECK(item.restore_eas[0] == pop_esi_ea);
                    }
                } else if (item.reg == Reg::EDI) {
                    saw_edi = true;
                    CHECK(item.save_ea == push_edi_save_ea);
                    CHECK(item.restore_eas.size() == 1);
                    if (item.restore_eas.size() == 1) {
                        CHECK(item.restore_eas[0] == pop_edi_ea);
                    }
                }
            }
            CHECK(saw_esi);
            CHECK(saw_edi);
            CHECK(facts.call_sites.size() == 1);
            if (facts.call_sites.size() == 1) {
                const CallSiteFact& site = facts.call_sites[0];
                CHECK(site.ea == call_ea);
                CHECK(site.kind == CallTargetKind::Direct);
                CHECK(site.target_ea == kTarget);
                CHECK(site.args.size() == 2);
                if (site.args.size() == 2) {
                    CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                    CHECK(site.args[0].imm == 4u);
                    CHECK(site.args[0].stack_off == 0);
                    CHECK(site.args[1].kind == CallArgFact::Kind::Gpr);
                    CHECK(site.args[1].gpr == Gpr32::Esi);
                    CHECK(site.args[1].source_ea == push_esi_arg_ea);
                    CHECK(site.args[1].stack_off == 4);
                }
                CHECK(site.has_cleanup);
                CHECK(site.cleanup_ea == cleanup_ea);
                CHECK(site.cleanup_bytes == 8u);
                CHECK(site.args_across_value_computation);
            }
            // The call-argument push esi must stay a call argument (not be
            // abandoned by the save/arg ambiguity or treated as a body save).
            const ValidatedInsn* arg_push = find_insn(analysis, push_esi_arg_ea);
            CHECK(arg_push != nullptr);
            if (arg_push != nullptr) {
                CHECK(arg_push->structure == StructuralKind::PushCallArg);
            }
            const ValidatedInsn* save_push =
                find_insn(analysis, push_esi_save_ea);
            CHECK(save_push != nullptr);
            if (save_push != nullptr) {
                CHECK(save_push->structure ==
                      StructuralKind::PushCalleeSaved);
            }
            // Call-result EAX is a must-defined return (return_defs), while
            // canonical exit_writes records explicit non-call writes only.
            CHECK(facts.return_defs.contains(Reg::EAX));
            CHECK(facts.exit_writes.mask() == 0);
            CHECK(facts.normal_returns.size() == 1);
            if (facts.normal_returns.size() == 1) {
                CHECK(facts.normal_returns[0].ea == ret_ea);
            }
            CHECK(!facts.eh_region.has_eh_frame_prologue);
            // ABI inference is unchanged and accepts the frameless facts.
            const age::engine::codegen::AbiFacts projected =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            age::engine::abi::GuestAbi abi;
            Diagnostic abi_diagnostic;
            CHECK(age::engine::abi::infer_generic_abi_from_facts(
                projected, kEa, age::engine::abi::EcxRolePolicy::AutoFromFacts,
                age::engine::abi::EcxRole::NotAParameter, &abi,
                &abi_diagnostic));
            CHECK(abi.params_count == 1);
            CHECK(abi.params.size() == 1);
            if (abi.params.size() == 1) {
                CHECK(abi.params[0].loc.kind ==
                      age::engine::abi::Location::Kind::Reg);
                CHECK(abi.params[0].loc.reg == Reg::ECX);
                CHECK(abi.params[0].is_this);
            }
            CHECK(abi.cleanup.owner ==
                  age::engine::abi::CleanupOwner::Caller);
            CHECK(abi.writes == facts.exit_writes);
            CHECK(abi.writes.mask() == 0);
        }
    }

    // Regression R1: an entry save push immediately before the call must not
    // be collected as a call argument. The same push cannot be both a
    // PushCalleeSaved/saved_restored save and a call arg.
    {
        EhAsm a(kEa);
        const guest_ea push_esi_ea = a.ea();
        a.emit({0x56});              // push esi (entry save)
        const guest_ea push_edi_ea = a.ea();
        a.emit({0x57});              // push edi (entry save)
        const guest_ea call_ea = a.ea();
        a.call_rel32(kTarget);       // call (no argument pushes before it)
        a.emit({0x83, 0xC4, 0x08});  // add esp,8
        const guest_ea pop_edi_ea = a.ea();
        a.emit({0x5F});              // pop edi
        const guest_ea pop_esi_ea = a.ea();
        a.emit({0x5E});              // pop esi
        a.emit({0xC3});              // ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(a.code, kEa, &analysis, &diagnostic));
        if (!analysis.insns.empty()) {
            const FunctionFacts& facts = analysis.facts;
            CHECK(facts.stack_base_model ==
                  age::engine::codegen::StackBaseModel::NoStackAccess);
            CHECK(facts.entry_live_in.mask() == 0);
            CHECK(facts.saved_restored.size() == 2);
            bool saw_esi = false;
            bool saw_edi = false;
            for (const SavedRestored& item : facts.saved_restored) {
                if (item.reg == Reg::ESI) {
                    saw_esi = true;
                    CHECK(item.save_ea == push_esi_ea);
                    CHECK(item.restore_eas.size() == 1);
                    if (item.restore_eas.size() == 1) {
                        CHECK(item.restore_eas[0] == pop_esi_ea);
                    }
                } else if (item.reg == Reg::EDI) {
                    saw_edi = true;
                    CHECK(item.save_ea == push_edi_ea);
                    CHECK(item.restore_eas.size() == 1);
                    if (item.restore_eas.size() == 1) {
                        CHECK(item.restore_eas[0] == pop_edi_ea);
                    }
                }
            }
            CHECK(saw_esi);
            CHECK(saw_edi);
            CHECK(facts.call_sites.size() == 1);
            if (facts.call_sites.size() == 1) {
                CHECK(facts.call_sites[0].ea == call_ea);
                CHECK(facts.call_sites[0].args.empty());
                CHECK(facts.call_sites[0].has_cleanup);
                CHECK(facts.call_sites[0].cleanup_bytes == 8u);
            }
            const ValidatedInsn* save_esi =
                find_insn(analysis, push_esi_ea);
            const ValidatedInsn* save_edi =
                find_insn(analysis, push_edi_ea);
            CHECK(save_esi != nullptr);
            CHECK(save_edi != nullptr);
            if (save_esi != nullptr) {
                CHECK(save_esi->structure ==
                      StructuralKind::PushCalleeSaved);
            }
            if (save_edi != nullptr) {
                CHECK(save_edi->structure ==
                      StructuralKind::PushCalleeSaved);
            }
        }
    }

    // Positive: explicit EAX write after the call shows exit_writes contains
    // EAX in a frameless function.
    {
        EhAsm a(kEa);
        a.emit({0x56});              // push esi
        a.emit({0x57});              // push edi
        a.emit({0x8B, 0xF9});        // mov edi,ecx
        a.emit({0x8D, 0x77, 0x10});  // lea esi,[edi+10h]
        a.emit({0x56});              // push esi
        a.emit({0x6A, 0x04});        // push 4
        a.call_rel32(kTarget);       // call
        a.emit({0x83, 0xC4, 0x08});  // add esp,8
        a.emit({0x5F});              // pop edi
        a.emit({0x5E});              // pop esi
        a.emit({0xB8, 0x01, 0x00, 0x00, 0x00});  // mov eax,1
        a.emit({0xC3});              // ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(a.code, kEa, &analysis, &diagnostic));
        if (!analysis.insns.empty()) {
            const FunctionFacts& facts = analysis.facts;
            CHECK(facts.stack_base_model ==
                  age::engine::codegen::StackBaseModel::NoStackAccess);
            CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
            CHECK(facts.return_defs.contains(Reg::EAX));
            CHECK(!facts.return_defs.contains(Reg::ESI));
            CHECK(!facts.return_defs.contains(Reg::EDI));
            CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        }
    }

    // Positive: 8-bit general read (mov cl,[eax]).
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x8B, 0xC1,        // mov eax,ecx
                             0x8A, 0x08,        // mov cl,[eax]
                             0xC3},             // ret
                            kEa, &analysis, &diagnostic));
        if (!analysis.insns.empty()) {
            const FunctionFacts& facts = analysis.facts;
            CHECK(facts.stack_base_model ==
                  age::engine::codegen::StackBaseModel::NoStackAccess);
            CHECK(facts.memory_reads.size() == 1);
            if (facts.memory_reads.size() == 1) {
                CHECK(facts.memory_reads[0].width_bits == 8);
                CHECK(facts.memory_reads[0].base == Reg::EAX);
                CHECK(!facts.memory_reads[0].has_index);
                CHECK(facts.memory_reads[0].ea == kEa + 2u);
            }
            CHECK(facts.memory_writes.empty());
            CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        }
    }

    // Positive: indexed 8-bit general read
    // (cmp byte ptr [eax+edi+10h],5Ch after defining EAX/EDI).
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x8B, 0xC1,              // mov eax,ecx
                             0x8B, 0xF8,              // mov edi,eax
                             0x80, 0x7C, 0x38, 0x10, 0x5C,
                             0xC3},                   // ret
                            kEa, &analysis, &diagnostic));
        if (!analysis.insns.empty()) {
            const FunctionFacts& facts = analysis.facts;
            CHECK(facts.stack_base_model ==
                  age::engine::codegen::StackBaseModel::NoStackAccess);
            CHECK(facts.memory_reads.size() == 1);
            if (facts.memory_reads.size() == 1) {
                CHECK(facts.memory_reads[0].width_bits == 8);
                CHECK(facts.memory_reads[0].base == Reg::EAX);
                CHECK(facts.memory_reads[0].has_index);
                CHECK(facts.memory_reads[0].index == Reg::EDI);
                CHECK(facts.memory_reads[0].disp == 0x10u);
                CHECK(facts.memory_reads[0].ea == kEa + 4u);
            }
            CHECK(facts.memory_writes.empty());
            CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        }
    }

    // Negative: EBP-relative local/arg/LEA, unmatched/wrong-order/non-callee
    // pops, unrestored/duplicate saves, ordinary value pushes/pops, esp
    // arithmetic, frame epilogue ops and fs:[0] all fail closed.
    expect_fail({0x8B, 0x45, 0xFC, 0xC3}, "frame_prologue", kEa,
                "frameless EBP-relative local");
    expect_fail({0x8B, 0x45, 0x08, 0xC3}, "frame_prologue", kEa,
                "frameless EBP-relative arg");
    expect_fail({0x8D, 0x45, 0xFC, 0xC3}, "frame_prologue", kEa,
                "frameless EBP-relative LEA");
    expect_fail({0x5E, 0xC3}, "frame_epilogue", kEa,
                "frameless unmatched pop esi");
    expect_fail({0x56, 0x57, 0x5E, 0x5F, 0xC3}, "frame_epilogue",
                kEa + 2u, "frameless wrong-order pop");
    expect_fail({0x58, 0xC3}, "frame_prologue", kEa,
                "frameless non-callee-saved pop");
    expect_fail({0x56, 0xC3}, "frame_epilogue", kEa + 1u,
                "frameless unrestored save");
    expect_fail({0x56, 0x56, 0xC3}, "frame_prologue", kEa + 1u,
                "frameless duplicate entry save");
    expect_fail({0x50, 0xC3}, "frame_prologue", kEa,
                "frameless unclaimed body push eax");
    expect_fail({0x83, 0xC4, 0x04, 0xC3}, "frame_prologue", kEa,
                "frameless add esp without call cleanup");
    expect_fail({0x83, 0xEC, 0x04, 0xC3}, "frame_prologue", kEa,
                "frameless sub esp");
    expect_fail({0x5D, 0xC3}, "frame_prologue", kEa,
                "frameless pop ebp");
    // `leave; ret` is still inside the strict no-stack leaf grammar (the leaf
    // does not use EBP/ESP); the shared dataflow rejects leave outside the
    // standard EBP frame.
    expect_fail({0xC9, 0xC3}, "frame_epilogue", kEa,
                "frameless leave");
    expect_fail({0x8B, 0xE5, 0xC3}, "frame_prologue", kEa,
                "frameless mov esp,ebp");
    expect_fail({0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0xC3}, "frame_prologue",
                kEa, "frameless fs:[0]");
    // hotpatch entry + frameless body is rejected (hotpatch only allows the
    // standard EBP prologue).
    expect_fail({0x8B, 0xFF, 0x56, 0x57, 0x5E, 0x5F, 0xC3}, "frame_prologue",
                kEa, "hotpatch + frameless");
}

int main() {
    test_union_validation_matrix();
    test_standard_frame_union_forms();
    test_stack_hint_dec_and_body_save();
    test_tail_jump_return();
    test_frame_accesses_and_lea();
    test_call_sites_all_kinds();
    test_call_args_across_ecx_setup();
    test_call_args_across_value_computation();
    test_register_call_target_setup();
    test_known_vtable_call_shapes();
    test_fixed_byte_stack_arg_read();
    test_prologue_local_seed();
    test_join_must_defined();
    test_body_fs0_negative();
    test_exit_writes_and_return_views();
    test_analysis_options_windows();
    test_prologue_control_flow_fail_closed();
    test_frameless_no_stack_guard();
    test_frameless_save_call();
    test_indexed_address_effects();
    test_value_pop_after_restore_use();
    test_failure_atomicity_and_single_classification();
    test_eh_frame_structure_and_unified_facts();
    test_leave_epilogue_standard_frame();
    test_hotpatch_entry_standard_frame();
    test_eh_setup_return_source_and_plain_ebp();
    test_eh_temp_push_live_in();
    test_eh_gs_local_seed();
    test_eh_body_fs0_policy();
    test_eh_structure_fail_closed();
    test_eh_push_cookie_triple();
    test_eh_multi_range_windows();
    test_frontend_window_helper();
    test_mul_setcc_neg_shl_stosd_forms();
    test_stosd_eax_source_read();
    test_body_save_reachability();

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
