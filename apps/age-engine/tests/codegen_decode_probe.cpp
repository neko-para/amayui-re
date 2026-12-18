// Module 03 S0a probe: x86-32 decode + normalized IR + V1 classification/flags.
//
// All expected values below are derived by hand from the Intel SDM (opcode
// encodings, operand/flag semantics) and the module 03 S0a allowed table. This
// probe never reads the game, saves, corpus listings, or the old emulator.

#include "codegen/classify.h"
#include "codegen/decode.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::codegen::BranchKind;
using age::engine::codegen::ClassifyResult;
using age::engine::codegen::Cond;
using age::engine::codegen::DecodeErrorKind;
using age::engine::codegen::DecodeResult;
using age::engine::codegen::DecodedInsn;
using age::engine::codegen::FlagsFacts;
using age::engine::codegen::FlagsMask;
using age::engine::codegen::Gpr32;
using age::engine::codegen::InsnRole;
using age::engine::codegen::Operand;
using age::engine::codegen::OperandKind;
using age::engine::codegen::Op;
using age::engine::codegen::Reg;
using age::engine::codegen::RegClass;
using age::engine::codegen::SegOverride;
using age::engine::codegen::StructuralKind;
using age::engine::codegen::kArithmeticFlags;
using age::engine::codegen::kFlagAf;
using age::engine::codegen::kFlagCf;
using age::engine::codegen::kFlagOf;
using age::engine::codegen::kFlagPf;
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

constexpr guest_ea kEa = 0x401000;

DecodeResult decode_bytes(std::initializer_list<u8> bytes, guest_ea ea) {
    return age::engine::codegen::decode_instruction(
        std::span<const u8>(bytes.begin(), bytes.size()), ea);
}

std::optional<DecodedInsn> must_decode(const char* label,
                                       std::initializer_list<u8> bytes,
                                       guest_ea ea = kEa) {
    DecodeResult result = decode_bytes(bytes, ea);
    if (!result.ok()) {
        std::fprintf(stderr, "FAIL %s: expected decode success, got kind=%s\n",
                     label,
                     age::engine::codegen::decode_error_kind_name(
                         result.error->kind));
        ++g_failures;
        return std::nullopt;
    }
    return result.insn;
}

void expect_reg(const Operand& operand, Gpr32 gpr, u8 width_bits) {
    CHECK(operand.kind == OperandKind::Reg);
    CHECK(operand.reg == Reg::gpr32(gpr));
    CHECK(operand.width_bits == width_bits);
}

void expect_imm(const Operand& operand, age::engine::u64 value,
                u8 width_bits, u8 imm_width_bits, bool relative) {
    CHECK(operand.kind == OperandKind::Imm);
    CHECK(operand.imm == value);
    CHECK(operand.width_bits == width_bits);
    CHECK(operand.imm_width_bits == imm_width_bits);
    CHECK(operand.imm_relative == relative);
}

void expect_flags(const FlagsFacts& flags, FlagsMask read, FlagsMask written,
                  FlagsMask undefined) {
    CHECK(flags.read == read);
    CHECK(flags.written == written);
    CHECK(flags.undefined == undefined);
}

void expect_classify_failure(const char* label, const DecodedInsn& insn,
                             const char* expected_code) {
    ClassifyResult result = age::engine::codegen::classify_v1(insn);
    if (result.ok()) {
        std::fprintf(stderr, "FAIL %s: expected classification failure\n", label);
        ++g_failures;
        return;
    }
    const Diagnostic& diagnostic = *result.diagnostic;
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "analyze");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr, "FAIL %s: expected code=%s got code=%s\n", label,
                     expected_code, diagnostic.code.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.insn_ea.has_value());
    CHECK(diagnostic.insn_ea.value() == insn.ea);
    CHECK(diagnostic.form.has_value());
    CHECK(!diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (diagnostic.mnemonic.has_value()) {
        CHECK(diagnostic.mnemonic.value() == insn.mnemonic);
    }
}

void test_structural() {
    {
        auto insn = must_decode("nop", {0x90});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 1);
            CHECK(insn->raw[0] == 0x90);
            CHECK(insn->op == Op::Nop);
            CHECK(insn->mnemonic == "nop");
            CHECK(insn->operand_count == 0);
            CHECK(insn->legacy_prefix_count == 0);
            CHECK(insn->branch == BranchKind::None);
            CHECK(insn->cond == Cond::None);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Direct);
            CHECK(result.facts->structure == StructuralKind::None);
            expect_flags(result.facts->flags, 0, 0, 0);
        }
    }
    {
        auto insn = must_decode("push ebp", {0x55});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 1);
            CHECK(insn->op == Op::Push);
            CHECK(insn->operand_count == 1);
            expect_reg(insn->operands[0], Gpr32::Ebp, 32);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::PushEbp);
        }
    }
    {
        auto insn = must_decode("pop ebp", {0x5D});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Pop);
            expect_reg(insn->operands[0], Gpr32::Ebp, 32);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::PopEbp);
        }
    }
    {
        auto insn = must_decode("mov ebp,esp", {0x89, 0xE5});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_reg(insn->operands[0], Gpr32::Ebp, 32);
            expect_reg(insn->operands[1], Gpr32::Esp, 32);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::SetFrameBase);
        }
    }
    {
        auto insn = must_decode("mov esp,ebp", {0x89, 0xEC});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_reg(insn->operands[1], Gpr32::Ebp, 32);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::RestoreStack);
        }
    }
    {
        auto insn = must_decode("mov ebp,esp (8B EC)", {0x8B, 0xEC});
        CHECK(insn);
        if (insn) {
            expect_reg(insn->operands[0], Gpr32::Ebp, 32);
            expect_reg(insn->operands[1], Gpr32::Esp, 32);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->structure == StructuralKind::SetFrameBase);
        }
    }
    {
        auto insn = must_decode("movzx eax,byte ptr [ecx+4]",
                                {0x0F, 0xB6, 0x41, 0x04});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Movzx);
            CHECK(insn->length == 4);
            CHECK(insn->mnemonic == "movzx");
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            CHECK(insn->operands[1].kind == OperandKind::Mem);
            CHECK(insn->operands[1].width_bits == 8);
            CHECK(insn->operands[1].mem.has_base);
            CHECK(insn->operands[1].mem.base == Reg::gpr32(Gpr32::Ecx));
            CHECK(insn->operands[1].mem.has_disp);
            CHECK(insn->operands[1].mem.disp == 4);
            expect_classify_failure("movzx in V1", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("sub esp,8", {0x83, 0xEC, 0x08});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Sub);
            CHECK(insn->length == 3);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_imm(insn->operands[1], 8, 32, 8, false);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::SubEspImm);
            // Guest ESP update is stripped, but x86 SUB still defines all six
            // arithmetic flags; the structural facts must not silently be 0.
            expect_flags(result.facts->flags, 0, kArithmeticFlags, 0);
        }
    }
    {
        auto insn = must_decode("sub esp,0x100", {0x81, 0xEC, 0x00, 0x01, 0x00, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Sub);
            CHECK(insn->length == 6);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_imm(insn->operands[1], 0x100, 32, 32, false);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::SubEspImm);
            expect_flags(result.facts->flags, 0, kArithmeticFlags, 0);
        }
    }
    {
        auto insn = must_decode("leave", {0xC9});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Leave);
            CHECK(insn->operand_count == 0);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::Leave);
        }
    }
    {
        auto insn = must_decode("ret", {0xC3});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Ret);
            CHECK(insn->operand_count == 0);
            CHECK(insn->legacy_prefix_count == 0);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::Ret);
        }
    }
    {
        auto insn = must_decode("ret imm16", {0xC2, 0x08, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Ret);
            CHECK(insn->length == 3);
            CHECK(insn->operand_count == 1);
            expect_imm(insn->operands[0], 8, 16, 16, false);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Structural);
            CHECK(result.facts->structure == StructuralKind::RetImm);
        }
    }
}

void test_values() {
    {
        auto insn = must_decode("mov eax,ecx", {0x89, 0xC8});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_reg(insn->operands[1], Gpr32::Ecx, 32);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Direct);
            expect_flags(result.facts->flags, 0, 0, 0);
        }
    }
    {
        auto insn = must_decode("mov ebx,imm32", {0xBB, 0x44, 0x33, 0x22, 0x11});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_reg(insn->operands[0], Gpr32::Ebx, 32);
            expect_imm(insn->operands[1], 0x11223344u, 32, 32, false);
            CHECK(insn->operands[1].imm_signed);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Direct);
        }
    }
    {
        auto insn = must_decode("mov eax,-1", {0xB8, 0xFF, 0xFF, 0xFF, 0xFF});
        CHECK(insn);
        if (insn) {
            expect_imm(insn->operands[1], 0xFFFFFFFFu, 32, 32, false);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
        }
    }

    struct BinaryCase {
        const char* label;
        std::initializer_list<u8> bytes;
        Op op;
        Gpr32 dst;
        Gpr32 src;
        bool logical;
    };
    const BinaryCase register_cases[] = {
        {"add eax,ecx", {0x01, 0xC8}, Op::Add, Gpr32::Eax, Gpr32::Ecx, false},
        {"sub ebx,ecx", {0x29, 0xCB}, Op::Sub, Gpr32::Ebx, Gpr32::Ecx, false},
        {"and eax,ebx", {0x21, 0xD8}, Op::And, Gpr32::Eax, Gpr32::Ebx, true},
        {"or ecx,edx", {0x09, 0xD1}, Op::Or, Gpr32::Ecx, Gpr32::Edx, true},
        {"xor eax,eax", {0x31, 0xC0}, Op::Xor, Gpr32::Eax, Gpr32::Eax, true},
        {"cmp eax,ecx", {0x39, 0xC8}, Op::Cmp, Gpr32::Eax, Gpr32::Ecx, false},
        {"test eax,ebx", {0x85, 0xD8}, Op::Test, Gpr32::Eax, Gpr32::Ebx, true},
    };
    for (const BinaryCase& test : register_cases) {
        auto insn = must_decode(test.label, test.bytes);
        CHECK(insn);
        if (!insn) {
            continue;
        }
        CHECK(insn->op == test.op);
        expect_reg(insn->operands[0], test.dst, 32);
        expect_reg(insn->operands[1], test.src, 32);
        ClassifyResult result = age::engine::codegen::classify_v1(*insn);
        CHECK(result.ok());
        if (result.ok()) {
            CHECK(result.facts->role == InsnRole::Direct);
            const FlagsMask written =
                test.logical ? (kFlagCf | kFlagPf | kFlagZf | kFlagSf | kFlagOf)
                             : kArithmeticFlags;
            const FlagsMask undefined = test.logical ? kFlagAf : 0;
            expect_flags(result.facts->flags, 0, written, undefined);
        }
    }

    struct ImmCase {
        const char* label;
        std::initializer_list<u8> bytes;
        Op op;
        Gpr32 dst;
        age::engine::u64 value;
        u8 imm_width;
        bool logical;
    };
    const ImmCase immediate_cases[] = {
        {"add eax,imm32", {0x05, 0x78, 0x56, 0x34, 0x12}, Op::Add, Gpr32::Eax,
         0x12345678u, 32, false},
        {"add eax,imm8(-128)", {0x83, 0xC0, 0x80}, Op::Add, Gpr32::Eax,
         0xFFFFFF80u, 8, false},
        {"sub ebx,imm32", {0x81, 0xEB, 0x78, 0x56, 0x34, 0x12}, Op::Sub,
         Gpr32::Ebx, 0x12345678u, 32, false},
        {"sub ebx,1", {0x83, 0xEB, 0x01}, Op::Sub, Gpr32::Ebx, 1, 8, false},
        {"and eax,imm32", {0x25, 0x78, 0x56, 0x34, 0x12}, Op::And, Gpr32::Eax,
         0x12345678u, 32, true},
        {"and ecx,imm8(0x0F)", {0x83, 0xE1, 0x0F}, Op::And, Gpr32::Ecx, 0x0F,
         8, true},
        {"or ecx,imm32", {0x81, 0xC9, 0x78, 0x56, 0x34, 0x12}, Op::Or,
         Gpr32::Ecx, 0x12345678u, 32, true},
        {"or ebx,1", {0x83, 0xCB, 0x01}, Op::Or, Gpr32::Ebx, 1, 8, true},
        {"xor edx,imm32", {0x81, 0xF2, 0x78, 0x56, 0x34, 0x12}, Op::Xor,
         Gpr32::Edx, 0x12345678u, 32, true},
        {"xor eax,1", {0x83, 0xF0, 0x01}, Op::Xor, Gpr32::Eax, 1, 8, true},
        {"cmp esi,imm32", {0x81, 0xFE, 0x78, 0x56, 0x34, 0x12}, Op::Cmp,
         Gpr32::Esi, 0x12345678u, 32, false},
        {"cmp eax,5", {0x83, 0xF8, 0x05}, Op::Cmp, Gpr32::Eax, 5, 8, false},
        {"test edi,imm32", {0xF7, 0xC7, 0x78, 0x56, 0x34, 0x12}, Op::Test,
         Gpr32::Edi, 0x12345678u, 32, true},
        {"test eax,imm32", {0xF7, 0xC0, 0x00, 0x01, 0x00, 0x00}, Op::Test,
         Gpr32::Eax, 0x100, 32, true},
    };
    for (const ImmCase& test : immediate_cases) {
        auto insn = must_decode(test.label, test.bytes);
        CHECK(insn);
        if (!insn) {
            continue;
        }
        CHECK(insn->op == test.op);
        expect_reg(insn->operands[0], test.dst, 32);
        expect_imm(insn->operands[1], test.value, 32, test.imm_width, false);
        CHECK(insn->operands[1].imm_signed);
        ClassifyResult result = age::engine::codegen::classify_v1(*insn);
        CHECK(result.ok());
        if (result.ok()) {
            CHECK(result.facts->role == InsnRole::Direct);
            const FlagsMask written =
                test.logical ? (kFlagCf | kFlagPf | kFlagZf | kFlagSf | kFlagOf)
                             : kArithmeticFlags;
            const FlagsMask undefined = test.logical ? kFlagAf : 0;
            expect_flags(result.facts->flags, 0, written, undefined);
        }
    }
}

void test_control() {
    {
        auto insn = must_decode("jmp rel8", {0xEB, 0x05});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 2);
            CHECK(insn->op == Op::Jmp);
            CHECK(insn->branch == BranchKind::Direct);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa + 2 + 5);
            CHECK(insn->cond == Cond::None);
            expect_imm(insn->operands[0], 5, 32, 8, true);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Direct);
            expect_flags(result.facts->flags, 0, 0, 0);
        }
    }
    {
        auto insn = must_decode("jmp rel32", {0xE9, 0x00, 0x00, 0x00, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 5);
            CHECK(insn->branch == BranchKind::Direct);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa + 5);
            expect_imm(insn->operands[0], 0, 32, 32, true);
        }
    }
    {
        auto insn = must_decode("jmp rel32(-5)", {0xE9, 0xFB, 0xFF, 0xFF, 0xFF});
        CHECK(insn);
        if (insn) {
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa);
        }
    }

    struct JccCase {
        u8 opcode;
        Cond cond;
        FlagsMask read;
    };
    const JccCase jcc_cases[] = {
        {0x70, Cond::O, kFlagOf},
        {0x71, Cond::No, kFlagOf},
        {0x72, Cond::B, kFlagCf},
        {0x73, Cond::Ae, kFlagCf},
        {0x74, Cond::E, kFlagZf},
        {0x75, Cond::Ne, kFlagZf},
        {0x76, Cond::Be, kFlagCf | kFlagZf},
        {0x77, Cond::A, kFlagCf | kFlagZf},
        {0x78, Cond::S, kFlagSf},
        {0x79, Cond::Ns, kFlagSf},
        {0x7A, Cond::P, kFlagPf},
        {0x7B, Cond::Np, kFlagPf},
        {0x7C, Cond::L, kFlagSf | kFlagOf},
        {0x7D, Cond::Ge, kFlagSf | kFlagOf},
        {0x7E, Cond::Le, kFlagZf | kFlagSf | kFlagOf},
        {0x7F, Cond::G, kFlagZf | kFlagSf | kFlagOf},
    };
    for (const JccCase& test : jcc_cases) {
        auto insn = must_decode("jcc rel8", {test.opcode, 0x10});
        CHECK(insn);
        if (!insn) {
            continue;
        }
        CHECK(insn->op == Op::Jcc);
        CHECK(insn->cond == test.cond);
        CHECK(insn->branch == BranchKind::Direct);
        CHECK(insn->branch_target.has_value());
        CHECK(insn->branch_target.value() == kEa + 2 + 0x10);
        ClassifyResult result = age::engine::codegen::classify_v1(*insn);
        CHECK(result.ok());
        if (result.ok()) {
            CHECK(result.facts->role == InsnRole::Direct);
            expect_flags(result.facts->flags, test.read, 0, 0);
        }
    }

    {
        auto insn =
            must_decode("je rel32", {0x0F, 0x84, 0x00, 0x00, 0x00, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 6);
            CHECK(insn->op == Op::Jcc);
            CHECK(insn->cond == Cond::E);
            CHECK(insn->branch == BranchKind::Direct);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa + 6);
            expect_imm(insn->operands[0], 0, 32, 32, true);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            expect_flags(result.facts->flags, kFlagZf, 0, 0);
        }
    }
    {
        auto insn = must_decode("jnz rel8(-5)", {0x75, 0xFB});
        CHECK(insn);
        if (insn) {
            CHECK(insn->cond == Cond::Ne);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa + 2 - 5);
            expect_imm(insn->operands[0], 0xFFFFFFFBu, 32, 8, true);
        }
    }
    {
        auto insn = must_decode("jno rel32(-5)",
                                {0x0F, 0x81, 0xFB, 0xFF, 0xFF, 0xFF});
        CHECK(insn);
        if (insn) {
            CHECK(insn->cond == Cond::No);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa + 6 - 5);
        }
    }
}

void test_negative_forms() {
    {
        auto insn = must_decode("mov eax,[ebx]", {0x8B, 0x03});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->operand_count == 2);
            const Operand& mem = insn->operands[1];
            CHECK(mem.kind == OperandKind::Mem);
            CHECK(mem.width_bits == 32);
            CHECK(mem.mem.has_base);
            CHECK(mem.mem.base == Reg::gpr32(Gpr32::Ebx));
            CHECK(!mem.mem.has_index);
            CHECK(!mem.mem.has_disp);
            CHECK(mem.mem.scale == 1);
            CHECK(mem.mem.segment == SegOverride::Ds);
            expect_classify_failure("mov mem", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("mov eax,[ebp+4]", {0x8B, 0x45, 0x04});
        CHECK(insn);
        if (insn) {
            const Operand& mem = insn->operands[1];
            CHECK(mem.kind == OperandKind::Mem);
            CHECK(mem.mem.has_base);
            CHECK(mem.mem.base == Reg::gpr32(Gpr32::Ebp));
            CHECK(mem.mem.has_disp);
            CHECK(mem.mem.disp == 4);
            CHECK(mem.mem.segment == SegOverride::Ss);
            expect_classify_failure("mov [ebp+4]", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("add eax,[ebx]", {0x03, 0x03});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Add);
            CHECK(insn->operands[1].kind == OperandKind::Mem);
            expect_classify_failure("add mem", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("mov al,bl", {0x88, 0xD8});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->operand_width_bits == 8);
            CHECK(insn->operands[0].kind == OperandKind::Reg);
            CHECK(insn->operands[0].reg.cls == RegClass::Gpr8);
            CHECK(insn->operands[0].reg.index == 0);  // AL
            CHECK(insn->operands[0].width_bits == 8);
            CHECK(insn->operands[1].reg.cls == RegClass::Gpr8);
            CHECK(insn->operands[1].reg.index == 3);  // BL
            expect_classify_failure("mov 8-bit", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("mov ax,cx", {0x66, 0x89, 0xC8});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->operand_width_bits == 16);
            CHECK(insn->legacy_prefix_count == 1);
            CHECK(insn->operand_size_override);
            CHECK(insn->operands[0].reg.cls == RegClass::Gpr16);
            CHECK(insn->operands[0].reg.index == 0);  // AX
            CHECK(insn->operands[0].width_bits == 16);
            expect_classify_failure("mov 16-bit", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("push eax", {0x50});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Push);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_classify_failure("push eax", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("pop eax", {0x58});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Pop);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_classify_failure("pop eax", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("mov eax,esp", {0x89, 0xE0});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_reg(insn->operands[1], Gpr32::Esp, 32);
            expect_classify_failure("mov eax,esp", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("mov eax,ebp", {0x89, 0xE8});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_reg(insn->operands[1], Gpr32::Ebp, 32);
            expect_classify_failure("mov eax,ebp", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("mov ebp,eax", {0x89, 0xC5});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            expect_classify_failure("mov ebp,eax", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("add eax,esp", {0x01, 0xE0});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Add);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_reg(insn->operands[1], Gpr32::Esp, 32);
            expect_classify_failure("add eax,esp", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("cmp ebp,eax", {0x39, 0xC5});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Cmp);
            expect_reg(insn->operands[0], Gpr32::Ebp, 32);
            expect_reg(insn->operands[1], Gpr32::Eax, 32);
            expect_classify_failure("cmp ebp,eax", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("add esp,eax", {0x01, 0xC4});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Add);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_reg(insn->operands[1], Gpr32::Eax, 32);
            expect_classify_failure("add esp,eax", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("and esp,-16", {0x83, 0xE4, 0xF0});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::And);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_classify_failure("and esp,-16", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("add esp,4", {0x83, 0xC4, 0x04});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Add);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_classify_failure("add esp,4", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("sub esp,eax", {0x29, 0xC4});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Sub);
            expect_reg(insn->operands[0], Gpr32::Esp, 32);
            expect_reg(insn->operands[1], Gpr32::Eax, 32);
            expect_classify_failure("sub esp,eax", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("xchg eax,esp", {0x94});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            expect_classify_failure("xchg eax,esp", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("mov eax,[esp+4]", {0x8B, 0x44, 0x24, 0x04});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->operands[1].kind == OperandKind::Mem);
            CHECK(insn->operands[1].mem.has_base);
            CHECK(insn->operands[1].mem.base == Reg::gpr32(Gpr32::Esp));
            expect_classify_failure("mov eax,[esp+4]", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("call rel32", {0xE8, 0x00, 0x00, 0x00, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "call");
            CHECK(insn->branch == BranchKind::Direct);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == kEa + 5);
            expect_classify_failure("call rel32", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("call eax", {0xFF, 0xD0});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "call");
            CHECK(insn->branch == BranchKind::IndirectReg);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_classify_failure("call eax", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("jmp eax", {0xFF, 0xE0});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Jmp);
            CHECK(insn->branch == BranchKind::IndirectReg);
            expect_reg(insn->operands[0], Gpr32::Eax, 32);
            expect_classify_failure("jmp eax", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("jmp [eax]", {0xFF, 0x20});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Jmp);
            CHECK(insn->branch == BranchKind::IndirectMem);
            CHECK(insn->operands[0].kind == OperandKind::Mem);
            expect_classify_failure("jmp [eax]", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("x87 fadd", {0xD8, 0xC1});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "fadd");
            CHECK(insn->operand_count == 2);
            CHECK(insn->operands[1].kind == OperandKind::Reg);
            CHECK(insn->operands[1].reg.cls == RegClass::St);
            CHECK(insn->operands[1].width_bits == 80);
            expect_classify_failure("x87 fadd", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("x87 fldz", {0xD9, 0xEE});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "fldz");
            CHECK(insn->operand_count == 0);
            expect_classify_failure("x87 fldz", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        // Probe-only V2 FP leaf scope normalizes only FLD; the operand is a
        // dword memory stack-argument slot. Older scopes still reject it.
        auto insn = must_decode("x87 fld dword ptr [ebp+8]",
                                {0xD9, 0x45, 0x08});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Fld);
            CHECK(insn->mnemonic == "fld");
            CHECK(insn->operand_count == 1);
            CHECK(insn->length == 3);
            CHECK(insn->operands[0].kind == OperandKind::Mem);
            CHECK(insn->operands[0].width_bits == 32);
            CHECK(insn->operands[0].mem.has_base);
            CHECK(insn->operands[0].mem.base == Reg::gpr32(Gpr32::Ebp));
            CHECK(insn->operands[0].mem.has_disp);
            CHECK(insn->operands[0].mem.disp == 8);
            expect_classify_failure("x87 fld dword [ebp+8]", *insn,
                                    "gen.esp_unsupported");
        }
    }
    {
        auto insn = must_decode("sse xorps", {0x0F, 0x57, 0xC0});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "xorps");
            CHECK(insn->operands[0].kind == OperandKind::Reg);
            CHECK(insn->operands[0].reg.cls == RegClass::Xmm);
            CHECK(insn->operands[0].width_bits == 128);
            expect_classify_failure("sse xorps", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("rep mov eax,ecx", {0xF3, 0x89, 0xC8});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->legacy_prefix_count == 1);
            CHECK(insn->rep == 0xF3);
            expect_classify_failure("rep mov", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("rep ret", {0xF3, 0xC3});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Ret);
            CHECK(insn->rep == 0xF3);
            expect_classify_failure("rep ret", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("lock add [eax],eax", {0xF0, 0x01, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Add);
            CHECK(insn->legacy_prefix_count == 1);
            CHECK(insn->lock);
            CHECK(insn->operands[0].kind == OperandKind::Mem);
            expect_classify_failure("lock add", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("seg fs mov reg", {0x64, 0x89, 0xC8});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->legacy_prefix_count == 1);
            CHECK(insn->seg_override == SegOverride::Fs);
            expect_classify_failure("segment override reg", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("seg fs mov mem", {0x64, 0x8B, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Mov);
            CHECK(insn->seg_override == SegOverride::Fs);
            CHECK(insn->operands[1].kind == OperandKind::Mem);
            CHECK(insn->operands[1].mem.segment == SegOverride::Fs);
            expect_classify_failure("segment override mem", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("multi-byte nop", {0x0F, 0x1F, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Nop);
            CHECK(insn->operand_count == 2);
            CHECK(insn->operands[0].kind == OperandKind::Mem);
            expect_classify_failure("multi-byte nop", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("retf", {0xCB});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "ret");
            CHECK(insn->operand_count == 0);
            expect_classify_failure("retf", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("retf imm16", {0xCA, 0x08, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "ret");
            expect_classify_failure("retf imm16", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("pushfd", {0x9C});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "pushfd");
            expect_classify_failure("pushfd", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("popfd", {0x9D});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "popfd");
            expect_classify_failure("popfd", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("int3", {0xCC});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "int3");
            expect_classify_failure("int3", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("shld", {0x0F, 0xA4, 0xC8, 0x01});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Shld);
            CHECK(insn->mnemonic == "shld");
            CHECK(insn->operand_count == 3);
            expect_classify_failure("shld", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("jecxz", {0xE3, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "jecxz");
            expect_classify_failure("jecxz", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("pause", {0xF3, 0x90});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "pause");
            CHECK(insn->legacy_prefix_count == 1);
            expect_classify_failure("pause", *insn,
                                    "gen.op_unclassified");
        }
    }
    {
        auto insn = must_decode("0x48 dec eax (no long mode)", {0x48});
        CHECK(insn);
        if (insn) {
            CHECK(insn->op == Op::Unclassified);
            CHECK(insn->mnemonic == "dec");
            CHECK(insn->operand_width_bits == 32);
            expect_classify_failure("dec eax", *insn,
                                    "gen.op_unclassified");
        }
    }
}

void test_decode_errors() {
    {
        DecodeResult result = age::engine::codegen::decode_instruction(
            std::span<const u8>{}, kEa);
        CHECK(!result.ok());
        CHECK(result.error.has_value());
        if (result.error) {
            CHECK(result.error->kind == DecodeErrorKind::EmptyInput);
            CHECK(result.error->ea == kEa);
            CHECK(result.error->byte_count == 0);
            CHECK(!result.error->reason.empty());
            Diagnostic diagnostic =
                age::engine::codegen::diagnostic_from_decode_error(*result.error);
            CHECK(diagnostic.phase == "analyze");
            CHECK(diagnostic.code == "gen.decode_error");
            CHECK(diagnostic.severity == "error");
            CHECK(diagnostic.insn_ea.has_value());
            CHECK(diagnostic.insn_ea.value() == kEa);
            CHECK(diagnostic.form.has_value());
            CHECK(diagnostic.form.value() == "decode_error:empty_input");
            CHECK(diagnostic.reason.find("0x00401000") != std::string::npos);
            CHECK(diagnostic.reason.find("no guest bytes available") !=
                  std::string::npos);
        }
    }
    {
        DecodeResult result = decode_bytes({0xB8, 0x78, 0x56, 0x34}, kEa);
        CHECK(!result.ok());
        if (result.error) {
            CHECK(result.error->kind == DecodeErrorKind::Truncated);
            CHECK(result.error->ea == kEa);
            CHECK(result.error->byte_count == 4);
            CHECK(result.error->bytes[0] == 0xB8);
            CHECK(result.error->bytes[3] == 0x34);
            Diagnostic diagnostic =
                age::engine::codegen::diagnostic_from_decode_error(*result.error);
            CHECK(diagnostic.code == "gen.decode_error");
            CHECK(diagnostic.form.has_value());
            CHECK(diagnostic.form.value() == "decode_error:truncated");
            CHECK(diagnostic.reason.find("B8 78 56 34") != std::string::npos);
            CHECK(diagnostic.reason.find("0x00401000") != std::string::npos);
            CHECK(!diagnostic.mnemonic.has_value());
        }
    }
    {
        DecodeResult result = decode_bytes({0x89}, kEa);
        CHECK(!result.ok());
        if (result.error) {
            CHECK(result.error->kind == DecodeErrorKind::Truncated);
            CHECK(result.error->byte_count == 1);
        }
    }
    {
        DecodeResult result = decode_bytes({0xFE, 0xFF}, kEa);
        CHECK(!result.ok());
        if (result.error) {
            CHECK(result.error->kind == DecodeErrorKind::InvalidEncoding);
            CHECK(result.error->byte_count == 2);
            CHECK(result.error->backend_status != 0);
            Diagnostic diagnostic =
                age::engine::codegen::diagnostic_from_decode_error(*result.error);
            CHECK(diagnostic.code == "gen.decode_error");
            CHECK(diagnostic.form.has_value());
            CHECK(diagnostic.form.value() == "decode_error:invalid_encoding");
            CHECK(diagnostic.reason.find("FE FF") != std::string::npos);
        }
    }
    {
        DecodeResult result = decode_bytes({0xFF, 0xFF}, kEa);
        CHECK(!result.ok());
        if (result.error) {
            CHECK(result.error->kind == DecodeErrorKind::InvalidEncoding);
        }
    }
    {
        // An encoding that never completes within the 15-byte x86 limit is a
        // loud decode failure, not a truncated instruction.
        std::array<u8, 16> too_long{};
        too_long.fill(0x66);
        too_long[15] = 0x90;
        DecodeResult result = age::engine::codegen::decode_instruction(
            std::span<const u8>(too_long), kEa);
        CHECK(!result.ok());
        if (result.error) {
            CHECK(result.error->kind == DecodeErrorKind::InstructionTooLong);
            CHECK(result.error->byte_count == 15);
            CHECK(result.error->bytes[0] == 0x66);
            Diagnostic diagnostic =
                age::engine::codegen::diagnostic_from_decode_error(*result.error);
            CHECK(diagnostic.code == "gen.decode_error");
            CHECK(diagnostic.form.has_value());
            CHECK(diagnostic.form.value() ==
                  "decode_error:instruction_too_long");
        }
    }
    {
        // vblendvps has four visible operands in 32-bit mode. The IR stores at
        // most three, so decode must fail loudly instead of truncating.
        DecodeResult result =
            decode_bytes({0xC4, 0xE3, 0x71, 0x4A, 0xC2, 0x30}, kEa);
        CHECK(!result.ok());
        if (result.error) {
            CHECK(result.error->kind ==
                  DecodeErrorKind::UnsupportedOperandCount);
            CHECK(result.error->byte_count == 6);
            CHECK(result.error->bytes[0] == 0xC4);
            CHECK(result.error->bytes[5] == 0x30);
            CHECK(result.error->mnemonic.has_value());
            CHECK(result.error->mnemonic.value() == "vblendvps");
            CHECK(result.error->reason.find("visible operands") !=
                  std::string::npos);
            Diagnostic diagnostic =
                age::engine::codegen::diagnostic_from_decode_error(*result.error);
            CHECK(diagnostic.code == "gen.decode_error");
            CHECK(diagnostic.form.has_value());
            CHECK(diagnostic.form.value() ==
                  "decode_error:unsupported_operand_count");
            CHECK(diagnostic.mnemonic.has_value());
            CHECK(diagnostic.mnemonic.value() == "vblendvps");
            CHECK(diagnostic.insn_ea.has_value());
            CHECK(diagnostic.insn_ea.value() == kEa);
        }
    }
    {
        // Trailing bytes after the first instruction are allowed; only the
        // decoded instruction length is consumed and copied into the IR.
        DecodeResult result = decode_bytes({0x90, 0x55}, kEa);
        CHECK(result.ok());
        if (result.insn) {
            CHECK(result.insn->length == 1);
            CHECK(result.insn->raw[0] == 0x90);
            CHECK(result.insn->op == Op::Nop);
        }
    }
}

void test_branch_widths() {
    {
        auto insn = must_decode("jmp rel8 (16-bit operand size)",
                                {0x66, 0xEB, 0x05});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 3);
            CHECK(insn->op == Op::Jmp);
            CHECK(insn->operand_width_bits == 16);
            CHECK(insn->branch == BranchKind::Direct);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() ==
                  static_cast<guest_ea>((kEa + 3u + 5u) & 0xFFFFu));
            expect_imm(insn->operands[0], 5, 16, 8, true);
            expect_classify_failure("16-bit jmp rel8", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("jmp rel16 (16-bit operand size)",
                                {0x66, 0xE9, 0x05, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 4);
            CHECK(insn->op == Op::Jmp);
            CHECK(insn->operand_width_bits == 16);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() ==
                  static_cast<guest_ea>((kEa + 4u + 5u) & 0xFFFFu));
            expect_imm(insn->operands[0], 5, 16, 16, true);
            expect_classify_failure("16-bit jmp rel16", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("jcc rel8 (16-bit operand size)",
                                {0x66, 0x74, 0x10});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 3);
            CHECK(insn->op == Op::Jcc);
            CHECK(insn->cond == Cond::E);
            CHECK(insn->operand_width_bits == 16);
            CHECK(insn->branch == BranchKind::Direct);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() ==
                  static_cast<guest_ea>((kEa + 3u + 0x10u) & 0xFFFFu));
            expect_imm(insn->operands[0], 0x10, 16, 8, true);
            expect_classify_failure("16-bit jcc rel8", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("jcc rel16 (16-bit operand size)",
                                {0x66, 0x0F, 0x84, 0x05, 0x00});
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 5);
            CHECK(insn->op == Op::Jcc);
            CHECK(insn->cond == Cond::E);
            CHECK(insn->operand_width_bits == 16);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() ==
                  static_cast<guest_ea>((kEa + 5u + 5u) & 0xFFFFu));
            expect_imm(insn->operands[0], 5, 16, 16, true);
            expect_classify_failure("16-bit jcc rel16", *insn,
                                    "gen.form_unsupported");
        }
    }
    {
        auto insn = must_decode("jcc rel8 negative (16-bit)",
                                {0x66, 0x75, 0xFB});
        CHECK(insn);
        if (insn) {
            CHECK(insn->cond == Cond::Ne);
            CHECK(insn->operand_width_bits == 16);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() ==
                  static_cast<guest_ea>((kEa + 3u - 5u) & 0xFFFFu));
            expect_imm(insn->operands[0], 0xFFFBu, 16, 8, true);
        }
    }
    {
        constexpr guest_ea kHighEa = 0xFFFFFFFEu;
        auto insn = must_decode("jmp rel8 wraps 32-bit IP", {0xEB, 0x05},
                                kHighEa);
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 2);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == 5u);
            ClassifyResult result = age::engine::codegen::classify_v1(*insn);
            CHECK(result.ok());
            CHECK(result.facts->role == InsnRole::Direct);
        }
    }
    {
        constexpr guest_ea kHighEa = 0xFFFFFFFEu;
        auto insn = must_decode("jmp rel32 wraps 32-bit IP",
                                {0xE9, 0x05, 0x00, 0x00, 0x00}, kHighEa);
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 5);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == 8u);
        }
    }
    {
        constexpr guest_ea kHighEa = 0xFFFFFFFEu;
        auto insn = must_decode("jcc rel32 wraps 32-bit IP",
                                {0x0F, 0x85, 0x05, 0x00, 0x00, 0x00}, kHighEa);
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 6);
            CHECK(insn->cond == Cond::Ne);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == 9u);
        }
    }
    {
        constexpr guest_ea kZeroEa = 0u;
        auto insn = must_decode("jmp rel8 negative wraps 32-bit IP",
                                {0xEB, 0xFB}, kZeroEa);
        CHECK(insn);
        if (insn) {
            CHECK(insn->length == 2);
            CHECK(insn->branch_target.has_value());
            CHECK(insn->branch_target.value() == 0xFFFFFFFDu);
        }
    }
}

}  // namespace

int main() {
    test_structural();
    test_values();
    test_control();
    test_branch_widths();
    test_negative_forms();
    test_decode_errors();
    std::printf("codegen decode probe: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
