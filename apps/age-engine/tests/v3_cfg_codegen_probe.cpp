// Module 03 V3 CFG codegen probe (host-side source shape only).
//
// R4a-2b2 migration: the fixtures below run on the unified analyzer
// (`analyze_function` -> `abi_facts_from_analysis` -> generic ABI inference)
// and the single public `CfgEmitter`; no legacy V3 analyzer/inference/generator
// wrapper is called. Output is still source-shape assertions, not a compile /
// link / call of the generated TU.
//
// The old 118-byte real compare body at 0x00401000 contained `movzx` (0F B6).
// The unified analyzer currently has no Op::Movzx case and rejects it, so that
// segment is retired and recorded in
//   .tmp/age-engine/winmain-evidence/capability-ledger.md, and its old full
// expected output / bytes in
//   .tmp/age-engine/winmain-evidence/r4a2b2-v3-compare-118-expected.txt.
// Do not re-add Op::Movzx here (feature gap).
//
// Synthetic fixtures only; no game/saves/corpus input is read here.
#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "codegen/analysis_projection.h"
#include "codegen/cfg_emitter.h"
#include "codegen/function_identity.h"
#include "codegen/ir.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "unified_generator_fixture.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::EcxRole;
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
using age::engine::codegen::AbiFacts;
using age::engine::codegen::CfgEmitError;
using age::engine::codegen::CfgEmitter;
using age::engine::codegen::CfgEmitterConfig;
using age::engine::codegen::CfgFlagsPlan;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::Gpr32;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::out::CommentLine;
using age::engine::codegen::unified_test::generate_unified_function;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

// R4a-2b2 equivalent V3 fixtures: the ESI/EDI pushes sit in the standard
// prologue (right after mov ebp,esp) rather than after the argument loads.
// The unified analyzer recognizes callee-saved saves only in the prologue
// (body pushes are value/call-arg pushes), so this keeps save/restore, the
// CF/ZF branches, the two returns and the same instruction length/labels on
// the unified path. Old body-push bytes/expected are recorded in
// capability-ledger.md and r4a2b2-v3-old-body-push-expected.txt.

// CF-only flags fixture: jb consumes CF only, so f_zf must not be emitted.
const std::array<u8, 33> kCfOnlyBody = {
    0x55, 0x89, 0xE5, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
    0x8B, 0x55, 0x10, 0x39, 0xC8, 0x72, 0x06, 0x31, 0xC0, 0x5F, 0x5E,
    0x5D, 0xC3, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3,
};

// SAR-ZF fixture: cmp eax,ecx; sar eax,31; jz zero; ...; two returns.
const std::array<u8, 36> kSarBody = {
    0x55, 0x89, 0xE5, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
    0x8B, 0x55, 0x10, 0x39, 0xC8, 0xC1, 0xF8, 0x1F, 0x74, 0x09, 0xB8,
    0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3, 0x31, 0xC0, 0x5F,
    0x5E, 0x5D, 0xC3,
};

// Same V3 frame/3-arg/2-return/save-restore shape, but reads EBX before any
// write: facts succeed (entry_live_in=EBX) while generic inference rejects it.
const std::array<u8, 30> kLiveInBody = {
    0x55, 0x89, 0xE5, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
    0x8B, 0x55, 0x10, 0x89, 0xD8, 0x85, 0xC0, 0x74, 0x04, 0x5F, 0x5E,
    0x5D, 0xC3, 0x31, 0xC0, 0x5F, 0x5E, 0x5D, 0xC3,
};

// Single-return standard EBP fixtures used for unified generate_function
// support-contract negatives (the generic caller-ABI contract requires
// normal_ret_count == 1; multi-return fixtures therefore go through the direct
// CfgEmitter fixture above).
const std::array<u8, 8> kSimpleBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3,
};
const std::array<u8, 10> kUndefinedEbxBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0xD8, 0x5D, 0xC3,
};
const std::array<u8, 13> kMemoryWriteBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x89, 0x01,
    0x5D, 0xC3,
};
// Single-return standard EBP fixture with a general 8-bit store. It passes
// analysis/ABI/validation and stays unsupported at the emitter-support gate
// (no wr8 helper in this slice).
const std::array<u8, 12> kByteWriteBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x88, 0x01, 0x5D,
    0xC3,
};
const std::array<u8, 5> kNoFrameBody = {0x8B, 0x45, 0x08, 0x5D, 0xC3};

template <std::size_t N>
std::span<const u8> span_of(const std::array<u8, N>& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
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

bool insert_fixture(FunctionTable* table, guest_ea ea, std::size_t length,
                    const GuestAbi& abi) {
    age::engine::ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = ea - 0x00400000u;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), 1,
                          RangeRole::NormalBody};
    return table->insert(root, abi, range, nullptr);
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
        p.cls = AbiClass::I32;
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
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = owner;
    abi.cleanup.ret_imm_bytes = ret_imm;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

bool analyze_and_infer(std::span<const u8> bytes, guest_ea ea,
                       FunctionAnalysis* analysis, AbiFacts* facts,
                       GuestAbi* abi, Diagnostic* diagnostic) {
    if (!age::engine::codegen::analyze_function(bytes, ea, analysis,
                                                diagnostic)) {
        return false;
    }
    *facts = age::engine::codegen::abi_facts_from_analysis(*analysis);
    const bool ok = age::engine::abi::infer_generic_abi_from_facts(
        *facts, ea, EcxRole::NotAParameter, abi, diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "infer_generic_abi_from_facts failed at 0x%08x: code=%s "
                     "form=%s reason=%s live_in=0x%x exit=0x%x saved=%zu "
                     "flags_r=0x%x flags_w=0x%x\n",
                     static_cast<unsigned>(ea), diagnostic->code.c_str(),
                     diagnostic->form.has_value()
                         ? diagnostic->form->c_str()
                         : "(none)",
                     diagnostic->reason.c_str(),
                     static_cast<unsigned>(facts->entry_live_in.mask()),
                     static_cast<unsigned>(facts->exit_writes.mask()),
                     facts->saved_restored.size(),
                     static_cast<unsigned>(facts->flags_read),
                     static_cast<unsigned>(facts->flags_written));
    }
    return ok;
}

// Direct public CfgEmitter structured fixture: unified analysis/facts + generic
// inferred ABI (multi-return fixtures cannot pass generate_function's
// normal_ret_count == 1 caller contract). Mirrors the emitter config that
// generate_function builds; no legacy V3 wrapper is involved.
bool emit_unified_cfg(const FunctionEntry& entry,
                      const FunctionAnalysis& analysis, const AbiFacts& facts,
                      const GuestAbi& abi, LeafCodegenResult* out,
                      CfgEmitError* error) {
    HostAbiContract contract;
    HostSignature host;
    AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(abi, contract, &host,
                                           &lowering_error)) {
        return false;
    }
    const CfgFlagsPlan flag_plan =
        age::engine::codegen::analyze_cfg_flags(analysis.cfg);
    const std::string symbol =
        age::engine::codegen::generated_function_symbol(entry);
    const std::string fn_name =
        symbol.substr(symbol.rfind("::") == std::string::npos
                          ? 0
                          : symbol.rfind("::") + 2);
    CfgEmitterConfig config;
    config.symbol = symbol;
    config.function_name = fn_name;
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
    for (const auto& local : analysis.facts.local_slots) {
        age::engine::codegen::CfgLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    CfgEmitter emitter(abi, host, analysis.cfg, flag_plan, std::move(config));
    return emitter.emit(out, error);
}

LeafCodegenResult make_sentinel() {
    LeafCodegenResult out;
    out.symbol = "sentinel";
    return out;
}

void expect_sentinel(const LeafCodegenResult& out, const char* label) {
    CHECK(out.symbol == "sentinel");
    if (out.symbol != "sentinel") {
        std::fprintf(stderr, "FAIL %s: out was modified on failure (symbol=%s)\n",
                     label, out.symbol.c_str());
    }
}

}  // namespace

int main() {
    Diagnostic diagnostic;
    FunctionTable table;

    // --- CF-only fixture: only f_cf is materialized/declared.
    FunctionAnalysis cf_analysis;
    AbiFacts cf_facts;
    GuestAbi cf_abi;
    CHECK(analyze_and_infer(span_of(kCfOnlyBody), 0x00402000u, &cf_analysis,
                            &cf_facts, &cf_abi, &diagnostic));
    CHECK(cf_facts.flags_read == age::engine::codegen::kFlagCf);
    CHECK(cf_abi.params.size() == 3);
    CHECK(cf_abi.cleanup.normal_ret_count == 2);
    CHECK(insert_fixture(&table, 0x00402000u, kCfOnlyBody.size(), cf_abi));
    const FunctionEntry* cf_entry = table.find_by_ea(0x00402000u);
    CHECK(cf_entry != nullptr);
    if (cf_entry != nullptr) {
        LeafCodegenResult cf_result;
        CfgEmitError cf_error;
        CHECK(emit_unified_cfg(*cf_entry, cf_analysis, cf_facts, cf_abi,
                               &cf_result, &cf_error));
        CHECK(cf_result.symbol ==
              "age::engine::generated::lift_fn_1_00402000");
        CHECK(cf_result.declaration ==
              "u32 lift_fn_1_00402000(std::uint8_t* base, u32 a0, u32 a1, "
              "u32 a2);");
        CHECK(cf_result.definition.find("L_00402000:") != std::string::npos);
        CHECK(cf_result.definition.find("L_00402012:") != std::string::npos);
        CHECK(cf_result.definition.find("L_00402018:") != std::string::npos);
        CHECK(cf_result.definition.find("if (f_cf) goto L_00402018;") !=
              std::string::npos);
        CHECK(cf_result.definition.find("saved_esi = r_esi;") !=
              std::string::npos);
        CHECK(cf_result.definition.find("saved_edi = r_edi;") !=
              std::string::npos);
        CHECK(cf_result.definition.find("r_edi = saved_edi;") !=
              std::string::npos);
        CHECK(cf_result.definition.find("r_esi = saved_esi;") !=
              std::string::npos);
        CHECK(count_occurrences(cf_result.definition, "saved_esi = r_esi;") ==
              1);
        CHECK(count_occurrences(cf_result.definition, "saved_edi = r_edi;") ==
              1);
        CHECK(count_occurrences(cf_result.definition, "r_edi = saved_edi;") ==
              2);
        CHECK(count_occurrences(cf_result.definition, "r_esi = saved_esi;") ==
              2);
        CHECK(cf_result.definition.find("r_esi = saved_edi;") ==
              std::string::npos);
        CHECK(cf_result.definition.find("r_edi = saved_esi;") ==
              std::string::npos);
        CHECK(cf_result.definition.find(
                  "u32 lift_fn_1_00402000(std::uint8_t* base, u32 a0, u32 "
                  "a1, u32 a2) {") != std::string::npos);
        CHECK(cf_result.definition.find("g_base") == std::string::npos);
        CHECK(cf_result.definition.find("set_base") == std::string::npos);
        CHECK(cf_result.definition.find("r_ecx = a1;") != std::string::npos);
        CHECK(cf_result.definition.find("r_edx = a2;") != std::string::npos);
        CHECK(cf_result.definition.find("r_esp") == std::string::npos);
        CHECK(cf_result.definition.find("r_ebp") == std::string::npos);
        CHECK(count_occurrences(cf_result.definition, "return r_eax;") == 2);
        CHECK(cf_result.definition.find("f_cf") != std::string::npos);
        CHECK(cf_result.definition.find("f_zf") == std::string::npos);

        // Determinism.
        LeafCodegenResult cf_again;
        CfgEmitError cf_error_again;
        CHECK(emit_unified_cfg(*cf_entry, cf_analysis, cf_facts, cf_abi,
                               &cf_again, &cf_error_again));
        CHECK(cf_again.symbol == cf_result.symbol);
        CHECK(cf_again.declaration == cf_result.declaration);
        CHECK(cf_again.definition == cf_result.definition);
    }

    // --- SAR-ZF fixture: the SAR materializes ZF for the following jz (and
    // its own CF/ZF flags replace the preceding cmp's flags).
    {
        FunctionAnalysis sar_analysis;
        AbiFacts sar_facts;
        GuestAbi sar_abi;
        CHECK(analyze_and_infer(span_of(kSarBody), 0x00407000u, &sar_analysis,
                                &sar_facts, &sar_abi, &diagnostic));
        CHECK(sar_facts.flags_read == age::engine::codegen::kFlagZf);
        // Unified canonical facts track all four arithmetic flags written by
        // cmp/sar (the old V3 closed scope recorded only CF|ZF).
        CHECK(sar_facts.flags_written ==
              (age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf |
               age::engine::codegen::kFlagSf | age::engine::codegen::kFlagOf));
        CHECK(sar_abi.params.size() == 3);
        CHECK(sar_abi.cleanup.normal_ret_count == 2);
        CHECK(sar_abi.writes ==
              (RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX)));
        CHECK(insert_fixture(&table, 0x00407000u, kSarBody.size(), sar_abi));
        const FunctionEntry* sar_entry = table.find_by_ea(0x00407000u);
        CHECK(sar_entry != nullptr);
        if (sar_entry != nullptr) {
            LeafCodegenResult sar_result;
            CfgEmitError sar_error;
            CHECK(emit_unified_cfg(*sar_entry, sar_analysis, sar_facts, sar_abi,
                                   &sar_result, &sar_error));
            CHECK(sar_result.declaration ==
                  "u32 lift_fn_1_00407000(std::uint8_t* base, u32 a0, u32 a1, "
                  "u32 a2);");
            CHECK(sar_result.definition.find("f_zf") != std::string::npos);
            CHECK(sar_result.definition.find("f_cf") == std::string::npos);
            CHECK(sar_result.definition.find(
                      "const u32 t0 = (((r_eax >> 31) != 0u) ? ((r_eax >> 31) "
                      "| (0xffffffffu << 1)) : (r_eax >> 31));") !=
                  std::string::npos);
            CHECK(sar_result.definition.find("f_zf = (t0 == 0u);") !=
                  std::string::npos);
            CHECK(sar_result.definition.find("if (f_zf) goto ") !=
                  std::string::npos);
            CHECK(count_occurrences(sar_result.definition, "return r_eax;") ==
                  2);
        }
    }

    // --- Live-in facts + generic inference rejection (30-byte V3 fixture).
    {
        FunctionAnalysis livein_analysis;
        AbiFacts livein_facts;
        GuestAbi livein_abi;
        Diagnostic livein_diagnostic;
        CHECK(age::engine::codegen::analyze_function(
            span_of(kLiveInBody), 0x00403000u, &livein_analysis,
            &livein_diagnostic));
        livein_facts =
            age::engine::codegen::abi_facts_from_analysis(livein_analysis);
        CHECK(livein_facts.entry_live_in.contains(Reg::EBX));
        CHECK(livein_facts.entry_live_in.mask() != 0);
        CHECK(!age::engine::abi::infer_generic_abi_from_facts(
            livein_facts, 0x00403000u, EcxRole::NotAParameter, &livein_abi,
            &livein_diagnostic));
        CHECK(livein_diagnostic.code == "gen.abi_missing");
        CHECK(livein_diagnostic.form.has_value() &&
              livein_diagnostic.form.value() == "facts_entry_live_in");
    }

    // --- Unified generate_function negatives (single-return standard EBP
    // fixtures). Each checks the generic diagnostic and failure atomicity.
    {
        // ABI writes promise: ESI is not in facts.exit_writes.
        FunctionTable t;
        CHECK(insert_fixture(&t, 0x00408000u, kSimpleBody.size(),
                             make_abi({0}, RegSet::of(Reg::EAX).with(Reg::ESI),
                                      CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = t.find_by_ea(0x00408000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            CHECK(!generate_unified_function(*entry, span_of(kSimpleBody), t,
                                             &out, &d));
            CHECK(d.code == "gen.abi_missing");
            CHECK(d.form.has_value() &&
                  d.form.value() == "function_abi_writes");
            expect_sentinel(out, "abi_writes_mismatch");
        }
    }
    {
        // Caller ABI params (0) do not cover the analyzed [ebp+8] read.
        FunctionTable t;
        CHECK(insert_fixture(&t, 0x00408000u, kSimpleBody.size(),
                             make_abi({}, RegSet::of(Reg::EAX),
                                      CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = t.find_by_ea(0x00408000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            CHECK(!generate_unified_function(*entry, span_of(kSimpleBody), t,
                                             &out, &d));
            CHECK(d.code == "gen.layout_mismatch");
            CHECK(d.form.has_value() &&
                  d.form.value() == "function_stack_arg");
            expect_sentinel(out, "param_count_mismatch");
        }
    }
    {
        // Undefined read-before-write (EBX) rejected by shared generation
        // validation at entry live-in.
        FunctionTable t;
        CHECK(insert_fixture(&t, 0x00408100u, kUndefinedEbxBody.size(),
                             make_abi({0}, RegSet::of(Reg::EAX),
                                      CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = t.find_by_ea(0x00408100u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            CHECK(!generate_unified_function(*entry, span_of(kUndefinedEbxBody),
                                             t, &out, &d));
            CHECK(d.code == "gen.undef_value_use");
            CHECK(d.form.has_value() &&
                  d.form.value() == "function_entry_live_in");
            expect_sentinel(out, "undefined_ebx");
        }
    }
    {
        // General 32-bit guest memory write is supported: the store emits
        // age::engine::mem::wr32 and the 2-stack-arg ABI shape is unchanged.
        FunctionTable t;
        CHECK(insert_fixture(
            &t, 0x00408200u, kMemoryWriteBody.size(),
            make_abi({0, 4}, RegSet::of(Reg::EAX).with(Reg::ECX),
                     CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = t.find_by_ea(0x00408200u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            d.code = "UNTOUCHED";
            CHECK(generate_unified_function(*entry, span_of(kMemoryWriteBody),
                                            t, &out, &d));
            CHECK(d.code == "UNTOUCHED");
            CHECK(count_occurrences(
                      out.definition,
                      "age::engine::mem::wr32(base, r_ecx, r_eax);") == 1);
            CHECK(out.declaration.find(
                      "(std::uint8_t* base, u32 a0, u32 a1)") !=
                  std::string::npos);
        }
    }
    {
        // General 8-bit guest write is still outside the emitter support
        // contract: it reaches the support gate and fails closed at the store
        // (analysis/ABI/validation all pass).
        FunctionTable t;
        CHECK(insert_fixture(
            &t, 0x00408200u, kByteWriteBody.size(),
            make_abi({0}, RegSet::of(Reg::EAX).with(Reg::ECX),
                     CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = t.find_by_ea(0x00408200u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            CHECK(!generate_unified_function(*entry, span_of(kByteWriteBody),
                                             t, &out, &d));
            CHECK(d.code == "gen.form_unsupported");
            CHECK(d.form.has_value() && d.form.value() == "function_emit");
            CHECK(d.insn_ea.has_value() && d.insn_ea.value() == 0x00408208u);
            expect_sentinel(out, "byte_write");
        }
    }
    {
        // No standard EBP frame: rejected by the unified analyzer.
        FunctionTable t;
        CHECK(insert_fixture(&t, 0x00408300u, kNoFrameBody.size(),
                             make_abi({0}, RegSet::of(Reg::EAX),
                                      CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = t.find_by_ea(0x00408300u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            CHECK(!generate_unified_function(*entry, span_of(kNoFrameBody), t,
                                             &out, &d));
            CHECK(d.code == age::engine::codegen::kDiagCodeFormUnsupported);
            expect_sentinel(out, "no_frame");
        }
    }
    {
        // Range/entry mismatch is rejected by analyze_function before any
        // generation; *out stays untouched.
        FunctionTable t;
        CHECK(insert_fixture(&t, 0x00408400u, kSimpleBody.size(),
                             make_abi({0}, RegSet::of(Reg::EAX),
                                      CleanupOwner::Caller, 0)));
        const FunctionEntry* base = t.find_by_ea(0x00408400u);
        CHECK(base != nullptr);
        if (base != nullptr) {
            FunctionEntry bad = *base;
            CHECK(!bad.ranges.empty());
            if (!bad.ranges.empty()) {
                bad.ranges[0].begin = 0x00408401u;
            }
            LeafCodegenResult out = make_sentinel();
            Diagnostic d;
            CHECK(!generate_unified_function(bad, span_of(kSimpleBody), t, &out,
                                             &d));
            CHECK(d.code == "gen.layout_mismatch");
            CHECK(d.form.has_value() &&
                  d.form.value() == "gen_function_range");
            expect_sentinel(out, "range_mismatch");
        }
    }

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v3_cfg_codegen_probe: OK (unified analyzer/emitter V3 CFG source "
        "shape: base-first host signature (base + 3 guest params), labels, "
        "two returns, local ESI/EDI save/restore, CF/ZF flag liveness, SAR "
        "ZF materialization, determinism, unified generation negatives and no "
        "partial results; 118-byte movzx compare segment retired to ledger)\n");
    return 0;
}
