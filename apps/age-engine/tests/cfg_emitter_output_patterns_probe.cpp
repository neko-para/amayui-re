// Module 03 R1.2 CfgEmitter real-output pattern probe.
//
// Covers the three CfgEmitter output patterns that the R0 characterization
// baseline does not reach (review-03-r1-outmodel M1):
//   - the f_of nested mask formula (cmp + jo),
//   - 8-bit register reads (low byte BL / high byte BH) feeding local writes,
//   - 32-bit and 8-bit host-local (local_mN) write statements.
//
// Pure synthetic fixtures: no AGE asset, .lst file, save or install tree is
// read. Expected literals are full generated strings captured before the R1.2
// CfgEmitter migration so the test also proves byte equality across it.
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "action_pipeline_harness.h"
#include "age/contracts/types.h"
#include "codegen/emit_util.h"
#include "codegen/flags_plan.h"
#include "codegen/function_codegen.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::ModuleFnDesc;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostSignature;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::codegen::CfgFlagsPlan;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PlanBundle;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::Gpr32;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::out::CommentLine;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

void expect_text(const char* label, const std::string& actual,
                 const std::string& expected) {
    if (actual == expected) {
        return;
    }
    ++g_failures;
    std::fprintf(stderr,
                 "FAIL %s\n  actual (%zu bytes):\n<<<\n%s\n>>>\n"
                 "  expected (%zu bytes):\n<<<\n%s\n>>>\n",
                 label, actual.size(), actual.c_str(), expected.size(),
                 expected.c_str());
}

GuestAbi make_abi(std::initializer_list<u16> stack_offs, RegSet writes,
                  CleanupOwner owner, u16 ret_imm) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = static_cast<u16>(stack_offs.size());
    std::size_t i = 0;
    for (u16 off : stack_offs) {
        GuestParam p;
        p.index = static_cast<u16>(i);
        p.cls = age::engine::abi::AbiClass::I32;
        p.size = 4;
        p.is_this = false;
        p.loc.kind = Location::Kind::Stack;
        p.loc.reg = Reg::NONE;
        p.loc.reg_hi = Reg::NONE;
        p.loc.reg_width = 32;
        p.loc.stack_off = off;
        p.loc.size = 4;
        abi.params.push_back(p);
        ++i;
    }
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = age::engine::abi::AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = owner;
    abi.cleanup.ret_imm_bytes = ret_imm;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

struct EmitOutcome {
    bool ok = false;
    LeafCodegenResult result;
};

EmitOutcome run_emitter(std::span<const u8> code, guest_ea ea,
                        const char* header_body) {
    EmitOutcome outcome;
    Diagnostic diagnostic;
    age::engine::codegen::FunctionAnalysis analysis;
    if (!age::engine::codegen::analyze_function(code, ea, &analysis,
                                                &diagnostic)) {
        std::fprintf(stderr, "analyze_function failed: %s %s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
        return outcome;
    }
    const RegSet writes =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EBX);
    const GuestAbi abi = make_abi({0, 4}, writes, CleanupOwner::Caller, 0);
    HostSignature host;
    age::engine::abi::AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(abi, HostAbiContract{}, &host,
                                           &lowering_error)) {
        std::fprintf(stderr, "lower_guest_abi failed: %s %s %s\n",
                     lowering_error.code.c_str(),
                     lowering_error.form.c_str(),
                     lowering_error.reason.c_str());
        ++g_failures;
        return outcome;
    }
    const CfgFlagsPlan flag_plan =
        age::engine::codegen::analyze_cfg_flags(analysis.cfg);
    if ((flag_plan.entry_live & age::engine::codegen::kCfgMaterializableFlags) !=
        0) {
        std::fprintf(stderr, "unexpected entry-live flags\n");
        ++g_failures;
        return outcome;
    }
    const std::string fn_name =
        "lift_fn_1_" + age::engine::codegen::detail::format_ea(ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    FunctionLoweringBinding binding;
    std::string binding_error;
    if (!age::engine::codegen::test_harness::build_direct_binding(
            analysis, abi, host, symbol, fn_name, {CommentLine{header_body}},
            &binding, &binding_error)) {
        std::fprintf(stderr, "binding builder failed: %s\n",
                     binding_error.c_str());
        ++g_failures;
        return outcome;
    }
    std::vector<PassDiagnostic> diagnostics;
    outcome.ok = age::engine::codegen::test_harness::run_direct_pipeline(
        analysis, binding, PlanBundle{}, &outcome.result, &diagnostics);
    if (!outcome.ok) {
        std::fprintf(stderr, "action pipeline failed");
        for (const PassDiagnostic& diagnostic : diagnostics) {
            std::fprintf(stderr, " [%s/%s insn=%s]",
                         diagnostic.code.c_str(), diagnostic.form.c_str(),
                         diagnostic.insn_ea.has_value() ? "set" : "null");
        }
        std::fprintf(stderr, "\n");
        ++g_failures;
    }
    return outcome;
}

// f_of nested mask: cmp eax,ecx; jo target; two returns.
const u8 kFofBody[] = {
    0x55u, 0x8Bu, 0xECu,
    0x8Bu, 0x45u, 0x08u,              // mov eax,[ebp+8]
    0x8Bu, 0x4Du, 0x0Cu,              // mov ecx,[ebp+0Ch]
    0x39u, 0xC8u,                     // cmp eax,ecx
    0x70u, 0x02u,                     // jo +2 -> 0x7000100f
    0x5Du, 0xC3u,                     // pop ebp; ret (fallthrough)
    0xB8u, 0x01u, 0x00u, 0x00u, 0x00u, // mov eax,1 (jo target)
    0x5Du, 0xC3u,                     // pop ebp; ret
};

// 8-bit low/high register reads written to a host-local slot plus a 32-bit
// host-local write.
const u8 kByteLocalBody[] = {
    0x55u, 0x8Bu, 0xECu,
    0x8Bu, 0x45u, 0x08u,              // mov eax,[ebp+8]
    0x8Bu, 0x4Du, 0x0Cu,              // mov ecx,[ebp+0Ch]
    0x89u, 0xC3u,                     // mov ebx,eax
    0x89u, 0x5Du, 0xFCu,              // mov [ebp-4],ebx
    0x88u, 0x5Du, 0xFCu,              // mov [ebp-4],bl
    0x88u, 0x7Du, 0xFCu,              // mov [ebp-4],bh
    0x5Du, 0xC3u,                     // pop ebp; ret
};

// General guest memory reads with a non-frame GPR base (R4a-2b2 L1): the
// unified emitter must keep active rd32/rd8 output coverage independent of the
// retired legacy compare fixture and legacy codegen probe.
// Both bodies read a stack argument into ECX, then do a general [ecx] read.
const u8 kGeneralRd32Body[] = {
    0x55u, 0x8Bu, 0xECu,
    0x8Bu, 0x4Du, 0x08u,              // mov ecx,[ebp+8]
    0x8Bu, 0x01u,                     // mov eax,[ecx] (general rd32)
    0x5Du, 0xC3u,                     // pop ebp; ret
};
const u8 kGeneralRd8Body[] = {
    0x55u, 0x8Bu, 0xECu,
    0x8Bu, 0x4Du, 0x08u,              // mov ecx,[ebp+8]
    0x8Au, 0x01u,                     // mov al,[ecx] (general rd8)
    0x5Du, 0xC3u,                     // pop ebp; ret
};

const std::string kExpectedGeneralRd32Definition = R"AGE03(// pattern fixture: general memory read (rd32)
u32 lift_fn_1_70003000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70003000:
{
        r_ecx = a0;
        r_eax = age::engine::mem::rd32(base, r_ecx);
        return r_eax;
}
})AGE03";
const std::string kExpectedGeneralRd8Definition = R"AGE03(// pattern fixture: general memory read (rd8)
u32 lift_fn_1_70004000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70004000:
{
        r_ecx = a0;
        const u32 t0 = static_cast<u32>(age::engine::mem::rd8(base, r_ecx));
        r_eax = (r_eax & 0xffffff00u) | (static_cast<u32>(t0) & 0xffu);
        return r_eax;
}
})AGE03";

const std::string kExpectedFofDefinition = R"AGE03(// pattern fixture: f_of nested mask (cmp/jo)
u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    bool f_of = false;
L_70001000:
{
        r_eax = a0;
        r_ecx = a1;
        const u32 t0 = (r_eax - r_ecx);
        f_of = ((((r_eax ^ r_ecx) & (r_eax ^ t0)) & 0x80000000u) != 0u);
        if (f_of) goto L_7000100f;
}
L_7000100d:
{
        return r_eax;
}
L_7000100f:
{
        r_eax = 0x00000001u;
        return r_eax;
}
})AGE03";
const std::string kExpectedByteLocalDefinition = R"AGE03(// pattern fixture: 8-bit reads/local writes
u32 lift_fn_1_70002000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    u32 local_m4 = 0u;
L_70002000:
{
        r_eax = a0;
        r_ecx = a1;
        r_ebx = r_eax;
        local_m4 = r_ebx;
        local_m4 = (local_m4 & 0xffffff00u) | (static_cast<u32>((r_ebx & 0xffu)) & 0xffu);
        local_m4 = (local_m4 & 0xffffff00u) | (static_cast<u32>(((r_ebx >> 8) & 0xffu)) & 0xffu);
        return r_eax;
}
})AGE03";

}  // namespace

int main() {
    {
        const EmitOutcome fof = run_emitter(
            std::span<const u8>(kFofBody, sizeof(kFofBody)), 0x70001000u,
            "pattern fixture: f_of nested mask (cmp/jo)");
        CHECK(fof.ok);
        expect_text("fof.symbol", fof.result.symbol,
                    "age::engine::generated::lift_fn_1_70001000");
        expect_text("fof.declaration", fof.result.declaration,
                    "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 a1);");
        expect_text("fof.definition", fof.result.definition,
                    kExpectedFofDefinition);
    }
    {
        const EmitOutcome bytes = run_emitter(
            std::span<const u8>(kByteLocalBody, sizeof(kByteLocalBody)),
            0x70002000u, "pattern fixture: 8-bit reads/local writes");
        CHECK(bytes.ok);
        expect_text("byte.symbol", bytes.result.symbol,
                    "age::engine::generated::lift_fn_1_70002000");
        expect_text("byte.declaration", bytes.result.declaration,
                    "u32 lift_fn_1_70002000(std::uint8_t* base, u32 a0, u32 a1);");
        expect_text("byte.definition", bytes.result.definition,
                    kExpectedByteLocalDefinition);
    }
    {
        const EmitOutcome rd32 = run_emitter(
            std::span<const u8>(kGeneralRd32Body, sizeof(kGeneralRd32Body)),
            0x70003000u, "pattern fixture: general memory read (rd32)");
        CHECK(rd32.ok);
        expect_text("rd32.symbol", rd32.result.symbol,
                    "age::engine::generated::lift_fn_1_70003000");
        expect_text("rd32.declaration", rd32.result.declaration,
                    "u32 lift_fn_1_70003000(std::uint8_t* base, u32 a0, u32 a1);");
        expect_text("rd32.definition", rd32.result.definition,
                    kExpectedGeneralRd32Definition);
    }
    {
        const EmitOutcome rd8 = run_emitter(
            std::span<const u8>(kGeneralRd8Body, sizeof(kGeneralRd8Body)),
            0x70004000u, "pattern fixture: general memory read (rd8)");
        CHECK(rd8.ok);
        expect_text("rd8.symbol", rd8.result.symbol,
                    "age::engine::generated::lift_fn_1_70004000");
        expect_text("rd8.declaration", rd8.result.declaration,
                    "u32 lift_fn_1_70004000(std::uint8_t* base, u32 a0, u32 a1);");
        expect_text("rd8.definition", rd8.result.definition,
                    kExpectedGeneralRd8Definition);
    }
    {
        // Unified generator path (analyze_function -> generate_function) on the
        // same general rd32 shape; this proves generic generate_function keeps
        // supporting the GPR-base general read (no capability was added).
        const std::span<const u8> code(kGeneralRd32Body,
                                       sizeof(kGeneralRd32Body));
        const guest_ea ea = 0x70003000u;
        FunctionTable table;
        ModuleFnDesc root{};
        root.ea = ea;
        root.module_id = 1;
        root.owner = 1;
        root.rva = 0;
        root.root_kind = age::engine::RootKind::OtherAddressTaken;
        const CodeRange range{ea,
                              static_cast<guest_ea>(ea + code.size()), 1,
                              RangeRole::NormalBody};
        const GuestAbi abi = make_abi(
            {0}, RegSet::of(Reg::EAX).with(Reg::ECX), CleanupOwner::Caller, 0);
        CHECK(table.insert(root, abi, range, nullptr));
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::analyze_function(code, ea, &analysis,
                                                         &diagnostic));
            GenerateInputs inputs;
            LeafCodegenResult out;
            CHECK(age::engine::codegen::generate_function(*entry, analysis,
                                                          inputs, &out,
                                                          &diagnostic));
            CHECK(out.symbol ==
                  "age::engine::generated::lift_fn_1_70003000");
            CHECK(out.declaration ==
                  "u32 lift_fn_1_70003000(std::uint8_t* base, u32 a0);");
            CHECK(out.definition.find(
                      "r_eax = age::engine::mem::rd32(base, r_ecx);") !=
                  std::string::npos);
        }
    }
    if (g_failures != 0) {
        std::fprintf(stderr, "cfg_emitter_output_patterns_probe: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf(
        "cfg_emitter_output_patterns_probe: OK (f_of nested mask, 8-bit "
        "low/high register reads, local_m 32/8-bit writes, general rd32/rd8 "
        "reads via the unified analyzer + CfgEmitter, unified generate_function "
        "general rd32)\n");
    return 0;
}
