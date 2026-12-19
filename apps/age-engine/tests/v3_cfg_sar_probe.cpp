// Module 03/12 synthetic V3 CFG SAR-ZF probe: tracked fixture runtime +
// unified analyzer/emitter source-shape checks.
//
// R4a-2b2 migration: the old build-time generator tool chain
// (age_engine_v3_cfg_sar_probe_gen_files -> v3_sar_leaf.{h,cpp}) is no longer
// a dependency of this test. The 36-byte fixture is embedded below, analyzed
// by the unified `analyze_function` + `abi_facts_from_analysis` + generic ABI
// inference, and emitted by the single public `CfgEmitter`; the runtime
// behavior is verified through the tracked hand-written fixture
// `tests/v3_cfg_sar_fixture.{h,cpp}` (same symbol / signature / semantics).
// The old generator tool/target remains in CMake until R4b deletes it.
//
// SYNTHETIC fixture; not AGE.EXE; unrelated
// to any real AGE function; no real AGE bytes/pin/function discovery.
//
// The fixture is `cmp eax,ecx; sar eax,31; jz zero; mov eax,1; ...; ret`
// with two returns. SAR count 31 writes CF and ZF; ZF = (result == 0).
// Therefore x in [0, 0x7FFFFFFF] -> 0 and x >= 0x80000000 -> 1. The cmp is
// deliberately overwritten by SAR: (x=5, ecx=6) and (x=0x80000000,
// ecx=0x80000000) would expose a missing/wrong SAR ZF definition.
// The generated function has the base-first host ABI
// lift_fn_65535_70002000(std::uint8_t* base, u32 a0, u32 a1, u32 a2);
// this fixture performs no guest memory read, so the base is passed as
// nullptr (unused; not a guest parameter).
#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>

#include "abi/abi_inference.h"
#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "codegen/analysis_projection.h"
#include "codegen/cfg_emitter.h"
#include "codegen/function_identity.h"
#include "codegen/ir.h"
#include "codegen/validator.h"
#include "v3_cfg_sar_fixture.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::CodeRange;
using age::engine::abi::EcxRole;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostSignature;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::CfgEmitError;
using age::engine::codegen::CfgEmitter;
using age::engine::codegen::CfgEmitterConfig;
using age::engine::codegen::CfgFlagsPlan;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::Gpr32;
using age::engine::codegen::LeafCodegenResult;

constexpr guest_ea kFixtureEa = 0x70002000u;
constexpr age::engine::u32 kProbeModuleId = 65535u;
constexpr age::engine::u32 kProbeRootOwner = 65535u;

// 36-byte SAR-ZF fixture bytes. R4a-2b2 equivalent: the ESI/EDI pushes sit
// in the standard prologue (right after mov ebp,esp) rather than after the
// argument loads, because the unified analyzer recognizes callee-saved saves
// only in the prologue (body pushes are value/call-arg pushes). Length,
// labels and semantics are unchanged. Old body-push bytes are recorded in
// capability-ledger.md and r4a2b2-v3-old-body-push-expected.txt.
const std::array<u8, 36> kFixtureBody = {
    0x55, 0x89, 0xE5, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
    0x8B, 0x55, 0x10, 0x39, 0xC8, 0xC1, 0xF8, 0x1F, 0x74, 0x09, 0xB8,
    0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3, 0x31, 0xC0, 0x5F,
    0x5E, 0x5D, 0xC3,
};

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

void expect_equal(const char* label, std::uint32_t actual,
                  std::uint32_t expected) {
    if (actual != expected) {
        std::fprintf(stderr, "FAIL v3_cfg_sar_probe: %s returned 0x%x, "
                             "expected 0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf("v3_cfg_sar_probe: %s = 0x%x (expected 0x%x)\n", label,
                    static_cast<unsigned>(actual),
                    static_cast<unsigned>(expected));
    }
}

std::size_t count_occurrences(const std::string& haystack,
                              const std::string& needle) {
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

}  // namespace

int main() {
    // --- Unified analyzer + generic inference + public CfgEmitter source
    // shape (no legacy V3 analyzer/inference/generator wrapper).
    {
        const std::span<const u8> bytes(kFixtureBody.data(),
                                        kFixtureBody.size());
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::analyze_function(bytes, kFixtureEa,
                                                     &analysis, &diagnostic));
        const AbiFacts facts =
            age::engine::codegen::abi_facts_from_analysis(analysis);
        CHECK(facts.flags_read == age::engine::codegen::kFlagZf);
        // Unified canonical facts track CF/ZF/SF/OF written by cmp/sar; the
        // old V3 closed scope reported only CF|ZF. Only ZF is live/consumed.
        CHECK(facts.flags_written ==
              (age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf |
               age::engine::codegen::kFlagSf | age::engine::codegen::kFlagOf));
        GuestAbi abi;
        CHECK(age::engine::abi::infer_generic_abi_from_facts(
            facts, kFixtureEa, EcxRole::NotAParameter, &abi, &diagnostic));
        CHECK(abi.params.size() == 3);
        CHECK(abi.cleanup.normal_ret_count == 2);
        CHECK(abi.writes ==
              (RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX)));

        age::engine::ModuleFnDesc root{};
        root.ea = kFixtureEa;
        root.module_id = kProbeModuleId;
        root.owner = kProbeRootOwner;
        root.rva = 0x2000u;
        root.root_kind = age::engine::RootKind::OtherAddressTaken;
        const CodeRange range{kFixtureEa,
                              static_cast<guest_ea>(kFixtureEa +
                                                    kFixtureBody.size()),
                              kProbeModuleId, RangeRole::NormalBody};
        age::engine::abi::FunctionTable table;
        CHECK(table.insert(root, abi, range, nullptr));
        const FunctionEntry* entry = table.find_by_ea(kFixtureEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            HostAbiContract contract;
            HostSignature host;
            AbiLoweringError lowering_error;
            CHECK(age::engine::abi::lower_guest_abi(abi, contract, &host,
                                                    &lowering_error));
            const CfgFlagsPlan flag_plan =
                age::engine::codegen::analyze_cfg_flags(analysis.cfg);
            CfgEmitterConfig config;
            config.symbol =
                age::engine::codegen::generated_function_symbol(*entry);
            config.function_name = "lift_fn_65535_70002000";
            config.local_registers = {
                static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
                static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
                static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi),
            };
            for (const auto& saved : facts.saved_restored) {
                switch (saved.reg) {
                    case Reg::EBX:
                        config.saved_slot_registers.push_back(
                            static_cast<u8>(Gpr32::Ebx));
                        break;
                    case Reg::ESI:
                        config.saved_slot_registers.push_back(
                            static_cast<u8>(Gpr32::Esi));
                        break;
                    case Reg::EDI:
                        config.saved_slot_registers.push_back(
                            static_cast<u8>(Gpr32::Edi));
                        break;
                    default:
                        break;
                }
            }
            CfgEmitter emitter(abi, host, analysis.cfg, flag_plan,
                               std::move(config));
            LeafCodegenResult result;
            CfgEmitError emit_error;
            CHECK(emitter.emit(&result, &emit_error));
            CHECK(result.symbol ==
                  "age::engine::generated::lift_fn_65535_70002000");
            CHECK(result.declaration ==
                  "u32 lift_fn_65535_70002000(std::uint8_t* base, u32 a0, "
                  "u32 a1, u32 a2);");
            CHECK(result.definition.find("f_zf") != std::string::npos);
            CHECK(result.definition.find("f_cf") == std::string::npos);
            CHECK(result.definition.find(
                      "const u32 t0 = (((r_eax >> 31) != 0u) ? ((r_eax >> 31) "
                      "| (0xffffffffu << 1)) : (r_eax >> 31));") !=
                  std::string::npos);
            CHECK(result.definition.find("f_zf = (t0 == 0u);") !=
                  std::string::npos);
            CHECK(result.definition.find("if (f_zf) goto ") !=
                  std::string::npos);
            CHECK(count_occurrences(result.definition, "return r_eax;") == 2);
        }
    }

    // --- Runtime semantics through the tracked fixture.
    using age::engine::generated::lift_fn_65535_70002000;
    expect_equal("x=5,ecx=6", lift_fn_65535_70002000(nullptr, 5u, 6u, 0u),
                 0u);
    expect_equal("x=0", lift_fn_65535_70002000(nullptr, 0u, 1u, 0u), 0u);
    expect_equal("x=0x7fffffff",
                 lift_fn_65535_70002000(nullptr, 0x7FFFFFFFu, 0u, 0u), 0u);
    expect_equal("x=0x80000000,ecx=same",
                 lift_fn_65535_70002000(nullptr, 0x80000000u, 0x80000000u,
                                       0u),
                 1u);
    expect_equal("x=0xffffffff",
                 lift_fn_65535_70002000(nullptr, 0xFFFFFFFFu, 0u, 0u), 1u);
    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v3_cfg_sar_probe: OK (SYNTHETIC V3 CFG SAR-ZF fixture; not AGE.EXE; "
        "unified analyze_function + generic ABI inference + CfgEmitter "
        "source shape; tracked fixture runtime x=5/0 -> 0; "
        "x=0x80000000/0xffffffff -> 1; SAR ZF overwrites cmp)\n");
    return 0;
}
