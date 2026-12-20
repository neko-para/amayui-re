// Module 03 F2a: frameless/no-stack ECX-this, caller/target this+Reg and
// call-argument clobber validation.
//
// Pure synthetic fixtures always run through the one unified path
// (analyze_function -> abi_facts_from_analysis -> facts-auto EcxRole ->
// FunctionTable -> resolve_call_plans -> generate_function). The optional
// real-AGE branch (argv[1]) uses 0x48E600 / 0x48E630 / 0x48E730 as identity
// locators only: it checks the root analyze/ABI/generate shape for the two
// frameless this leaves and asserts 0x48E730 stays abi_failed with
// facts_ecx_role (no aggregate coverage count and no WinMain claim).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/call_plan.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_codegen.h"
#include "codegen/function_extent.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "loader/pe_image.h"
#include "threads/frame_plan.h"
#include "unified_generator_fixture.h"

namespace {

using age::engine::Diagnostic;
using age::engine::ModuleFnDesc;
using age::engine::ModuleId;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::EcxRole;
using age::engine::abi::EcxRolePolicy;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::RootKind;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallArgSource;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::Gpr32;
using age::engine::codegen::CallResolutionError;
using age::engine::codegen::CallResolutionInputs;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionAnalysisOptions;
using age::engine::codegen::FunctionExtent;
using age::engine::codegen::FunctionExtentInputs;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::StackBaseModel;
using age::engine::threads::FramePlan;
using age::engine::threads::FrameSlot;
using age::engine::threads::FrameSlotKind;
using age::engine::threads::FrameSlotPurpose;

namespace loader = age::engine::loader;

using Bytes = std::vector<u8>;

constexpr ModuleId kModuleId = 1;
constexpr guest_ea kCallerEa = 0x70001000u;
constexpr guest_ea kTargetAEa = 0x70002000u;
constexpr guest_ea kTargetBEa = 0x70003000u;
constexpr guest_ea kLeafEa = 0x70004000u;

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

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

LeafCodegenResult sentinel_result() {
    LeafCodegenResult out;
    out.symbol = "SENTINEL_SYMBOL";
    out.declaration = "SENTINEL_DECL";
    out.definition = "SENTINEL_DEF";
    return out;
}

bool is_sentinel(const LeafCodegenResult& out) {
    return out.symbol == "SENTINEL_SYMBOL" &&
           out.declaration == "SENTINEL_DECL" &&
           out.definition == "SENTINEL_DEF";
}

void print_diagnostic(const char* label, const Diagnostic& d) {
    std::fprintf(stderr, "  %s: code=%s form=%s reason=%s\n", label,
                 d.code.c_str(), d.form.value_or("").c_str(),
                 d.reason.c_str());
}

const age::engine::codegen::ValidatedInsn* find_insn(
    const FunctionAnalysis& analysis, guest_ea ea) {
    for (const auto& insn : analysis.insns) {
        if (insn.insn.ea == ea) {
            return &insn;
        }
    }
    return nullptr;
}

struct Asm {
    explicit Asm(guest_ea base_) : base(base_) {}
    guest_ea ea() const {
        return static_cast<guest_ea>(base + code.size());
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
    void mov_ecx_imm(u32 value) {
        emit({0xB9});
        le32(value);
    }
    void mov_eax_imm(u32 value) {
        emit({0xB8});
        le32(value);
    }
    void push_imm32(u32 value) {
        emit({0x68});
        le32(value);
    }
    void call(guest_ea target) {
        const guest_ea at = ea();
        emit({0xE8});
        le32(static_cast<u32>(target - (at + 5)));
    }
    guest_ea base = 0;
    Bytes code;
};

GuestParam make_stack_param(u16 index, u16 stack_off) {
    GuestParam p;
    p.index = index;
    p.cls = AbiClass::I32;
    p.size = 4;
    p.is_this = false;
    p.loc.kind = Location::Kind::Stack;
    p.loc.reg = Reg::NONE;
    p.loc.reg_hi = Reg::NONE;
    p.loc.reg_width = 32;
    p.loc.stack_off = stack_off;
    p.loc.size = 4;
    return p;
}

GuestParam make_reg_param(u16 index, Reg reg, bool is_this) {
    GuestParam p;
    p.index = index;
    p.cls = AbiClass::I32;
    p.size = 4;
    p.is_this = is_this;
    p.loc.kind = Location::Kind::Reg;
    p.loc.reg = reg;
    p.loc.reg_hi = Reg::NONE;
    p.loc.reg_width = 32;
    p.loc.stack_off = 0;
    p.loc.size = 4;
    return p;
}

GuestAbi base_abi() {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = RegSet::of(Reg::EAX);
    return abi;
}

GuestAbi make_stack_abi(std::size_t params, RegSet writes,
                        CleanupOwner owner, u16 ret_imm) {
    GuestAbi abi = base_abi();
    abi.writes = writes;
    abi.cleanup.owner = owner;
    abi.cleanup.ret_imm_bytes = ret_imm;
    for (std::size_t i = 0; i < params; ++i) {
        abi.params.push_back(
            make_stack_param(static_cast<u16>(i),
                             static_cast<u16>(i * 4)));
    }
    abi.params_count = static_cast<u16>(abi.params.size());
    return abi;
}

GuestAbi make_this_stack_abi(std::size_t stack_params, RegSet writes,
                             CleanupOwner owner, u16 ret_imm,
                             bool is_this) {
    GuestAbi abi = base_abi();
    abi.writes = writes;
    abi.cleanup.owner = owner;
    abi.cleanup.ret_imm_bytes = ret_imm;
    abi.params.push_back(make_reg_param(0, Reg::ECX, is_this));
    for (std::size_t i = 0; i < stack_params; ++i) {
        abi.params.push_back(make_stack_param(
            static_cast<u16>(1 + i), static_cast<u16>(i * 4)));
    }
    abi.params_count = static_cast<u16>(abi.params.size());
    if (is_this) {
        abi.this_unused = false;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        abi.this_loc.reg_hi = Reg::NONE;
        abi.this_loc.reg_width = 32;
        abi.this_loc.size = 4;
    }
    return abi;
}

bool insert_entry_ranges(FunctionTable* table, guest_ea ea, const GuestAbi& abi,
                         std::span<const CodeRange> ranges) {
    ModuleFnDesc desc{};
    desc.ea = ea;
    desc.module_id = kModuleId;
    desc.owner = 1;
    desc.rva = 0;
    desc.root_kind = RootKind::OtherAddressTaken;
    return table->insert(desc, abi, ranges, nullptr);
}

bool insert_entry(FunctionTable* table, guest_ea ea, std::size_t length,
                  const GuestAbi& abi) {
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), kModuleId,
                          RangeRole::NormalBody};
    return insert_entry_ranges(table, ea, abi,
                               std::span<const CodeRange>(&range, 1));
}

bool analyze_bytes(const Bytes& code, guest_ea ea, FunctionAnalysis* analysis,
                   Diagnostic* diagnostic) {
    return age::engine::codegen::analyze_function(bytes_span(code), ea,
                                                  analysis, diagnostic);
}

bool infer_auto(const AbiFacts& facts, guest_ea ea, GuestAbi* abi,
                Diagnostic* diagnostic) {
    return age::engine::abi::infer_generic_abi_from_facts(
        facts, ea, EcxRolePolicy::AutoFromFacts, EcxRole::NotAParameter, abi,
        diagnostic);
}

bool insert_analyzed_root(const Bytes& code, guest_ea ea,
                          FunctionTable* table, GuestAbi* abi_out,
                          Diagnostic* diagnostic) {
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, ea, &analysis, diagnostic)) {
        return false;
    }
    const AbiFacts facts = age::engine::codegen::abi_facts_from_analysis(analysis);
    GuestAbi abi;
    if (!infer_auto(facts, ea, &abi, diagnostic)) {
        return false;
    }
    if (!insert_entry(table, ea, code.size(), abi)) {
        return false;
    }
    if (abi_out != nullptr) {
        *abi_out = abi;
    }
    return true;
}

const GuestAbi* entry_abi(const FunctionTable& table, guest_ea ea) {
    const FunctionEntry* entry = table.find_by_ea(ea);
    return entry == nullptr ? nullptr : &entry->abi;
}

// 0x48E600 shape (frameless, no stack/call, 5 general stores, ret).
const Bytes k48e600Shape = {
    0x8B, 0xC1,                          // mov eax,ecx
    0x31, 0xC9,                          // xor ecx,ecx
    0xC7, 0x00, 0x78, 0x56, 0x34, 0x12,  // mov dword [eax],0x12345678
    0x89, 0x48, 0x04,                    // mov [eax+4],ecx
    0x89, 0x48, 0x08,                    // mov [eax+8],ecx
    0x89, 0x48, 0x0C,                    // mov [eax+0Ch],ecx
    0x89, 0x48, 0x14,                    // mov [eax+14h],ecx
    0xC3,                                // ret
};

// 0x48E630 shape (frameless, one general read, ret).
const Bytes k48e630Shape = {
    0x8B, 0x41, 0x10,  // mov eax,[ecx+10h]
    0xC3,              // ret
};

// 0x4D49E0 shape: standard EBP, ECX this, two stack args, [ecx+150/154] stores,
// pop ebp; ret 8.
const Bytes k4d49e0Shape = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C,
    0x89, 0x81, 0x50, 0x01, 0x00, 0x00,
    0x89, 0x91, 0x54, 0x01, 0x00, 0x00,
    0x5D, 0xC2, 0x08, 0x00,
};

// ---------------------------------------------------------------------------
// Frameless no-stack leaf: analysis facts, facts-auto role, ABI, root codegen.
// ---------------------------------------------------------------------------
void test_frameless_leaf_and_abi() {
    {
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(k48e600Shape, kLeafEa, &analysis, &diagnostic));
        if (!analysis.facts.entry_live_in.mask() && analysis.insns.empty()) {
            return;
        }
        const auto& facts = analysis.facts;
        CHECK(facts.stack_base_model == StackBaseModel::NoStackAccess);
        CHECK(!facts.frame_unknown);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(facts.exit_writes ==
              (RegSet::of(Reg::EAX).with(Reg::ECX)));
        CHECK(facts.return_defs ==
              (RegSet::of(Reg::EAX).with(Reg::ECX)));
        CHECK(facts.stack_arg_reads.empty());
        CHECK(facts.saved_restored.empty());
        CHECK(facts.local_slots.empty());
        CHECK(facts.prologue_setup_writes.mask() == 0);
        CHECK(facts.memory_writes.size() == 5);
        CHECK(facts.memory_reads.empty());
        CHECK(facts.normal_returns.size() == 1);
        CHECK(facts.call_sites.empty());
        // Instruction 0 is ordinary body code, not a prologue seed.
        CHECK(!facts.insn_definedness.empty());
        if (!facts.insn_definedness.empty()) {
            CHECK(facts.insn_definedness[0].ea == kLeafEa);
            CHECK(facts.insn_definedness[0].gpr_defined_before[0] == 0);
        }
        const AbiFacts projected =
            age::engine::codegen::abi_facts_from_analysis(analysis);
        // facts-auto role: {ECX} -> ThisParameter.
        EcxRole role = EcxRole::NotAParameter;
        Diagnostic role_diagnostic;
        CHECK(age::engine::abi::select_ecx_role_from_facts(
            projected, kLeafEa, &role, &role_diagnostic));
        CHECK(role == EcxRole::ThisParameter);

        GuestAbi abi;
        Diagnostic abi_diagnostic;
        CHECK(infer_auto(projected, kLeafEa, &abi, &abi_diagnostic));
        CHECK(abi.params_count == 1);
        CHECK(abi.params.size() == 1);
        if (abi.params.size() == 1) {
            CHECK(abi.params[0].index == 0);
            CHECK(abi.params[0].cls == AbiClass::I32);
            CHECK(abi.params[0].size == 4);
            CHECK(abi.params[0].loc.kind == Location::Kind::Reg);
            CHECK(abi.params[0].loc.reg == Reg::ECX);
            CHECK(abi.params[0].is_this);
        }
        CHECK(abi.this_loc.kind == Location::Kind::Reg);
        CHECK(abi.this_loc.reg == Reg::ECX);
        CHECK(!abi.this_unused);
        CHECK(abi.cleanup.owner == CleanupOwner::Caller);
        CHECK(abi.cleanup.ret_imm_bytes == 0);
        CHECK(abi.cleanup.unique_ret);
        CHECK(abi.cleanup.normal_ret_count == 1);
        CHECK(abi.ret.kind == RetKind::I32);
        CHECK(abi.writes == facts.exit_writes);

        FunctionTable table;
        CHECK(insert_entry(&table, kLeafEa, k48e600Shape.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(kLeafEa);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        LeafCodegenResult result;
        Diagnostic gen_diagnostic;
        gen_diagnostic.code = "UNTOUCHED";
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *entry, bytes_span(k48e600Shape), table, &result,
            &gen_diagnostic));
        CHECK(gen_diagnostic.code == "UNTOUCHED");
        CHECK(result.symbol ==
              "age::engine::generated::lift_fn_1_70004000");
        CHECK(result.declaration ==
              "u32 lift_fn_1_70004000(std::uint8_t* base, u32 this_ptr);");
        CHECK(result.definition.find("r_ecx = this_ptr;") !=
              std::string::npos);
        CHECK(result.definition.find("age::engine::mem::wr32(") !=
              std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);
    }
    {
        // Second real shape: mov eax,[ecx+10h]; ret.
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(k48e630Shape, kLeafEa, &analysis, &diagnostic));
        const auto& facts = analysis.facts;
        CHECK(facts.stack_base_model == StackBaseModel::NoStackAccess);
        CHECK(!facts.frame_unknown);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(facts.exit_writes == RegSet::of(Reg::EAX));
        CHECK(facts.memory_reads.size() == 1);
        CHECK(facts.memory_writes.empty());
        CHECK(facts.normal_returns.size() == 1);
        const AbiFacts projected =
            age::engine::codegen::abi_facts_from_analysis(analysis);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        CHECK(infer_auto(projected, kLeafEa, &abi, &abi_diagnostic));
        CHECK(abi.params_count == 1);
        if (abi.params.size() == 1) {
            CHECK(abi.params[0].loc.kind == Location::Kind::Reg);
            CHECK(abi.params[0].loc.reg == Reg::ECX);
            CHECK(abi.params[0].is_this);
        }
        CHECK(!abi.this_unused);
        CHECK(abi.writes == RegSet::of(Reg::EAX));

        FunctionTable table;
        CHECK(insert_entry(&table, kLeafEa, k48e630Shape.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(kLeafEa);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        LeafCodegenResult result;
        Diagnostic gen_diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *entry, bytes_span(k48e630Shape), table, &result,
            &gen_diagnostic));
        CHECK(result.symbol ==
              "age::engine::generated::lift_fn_1_70004000");
        CHECK(result.declaration ==
              "u32 lift_fn_1_70004000(std::uint8_t* base, u32 this_ptr);");
        CHECK(result.definition.find("age::engine::mem::rd32(") !=
              std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);
    }
}

// EBP ECX this + two stack args: facts-auto This, ABI cleanup Callee/8, root
// generation with (base, this_ptr, a0, a1).
void test_ebp_this_stack_root() {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(k4d49e0Shape, kCallerEa, &analysis, &diagnostic));
    if (analysis.facts.entry_live_in.mask() == 0) {
        std::fprintf(stderr, "note: k4d49e0 shape analyzed without live-in\n");
    }
    const auto& facts = analysis.facts;
    CHECK(facts.stack_base_model == StackBaseModel::EbpFrame);
    CHECK(!facts.frame_unknown);
    CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(facts.exit_writes == (RegSet::of(Reg::EAX).with(Reg::EDX)));
    CHECK(facts.stack_arg_reads.size() == 2);
    CHECK(facts.normal_returns.size() == 1);
    if (!facts.normal_returns.empty()) {
        CHECK(facts.normal_returns[0].ret_imm_bytes == 8);
    }
    const AbiFacts projected =
        age::engine::codegen::abi_facts_from_analysis(analysis);
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    CHECK(infer_auto(projected, kCallerEa, &abi, &abi_diagnostic));
    CHECK(abi.params_count == 3);
    CHECK(abi.params.size() == 3);
    if (abi.params.size() == 3) {
        CHECK(abi.params[0].loc.kind == Location::Kind::Reg);
        CHECK(abi.params[0].loc.reg == Reg::ECX);
        CHECK(abi.params[0].is_this);
        CHECK(abi.params[1].loc.kind == Location::Kind::Stack);
        CHECK(abi.params[1].loc.stack_off == 0);
        CHECK(abi.params[2].loc.kind == Location::Kind::Stack);
        CHECK(abi.params[2].loc.stack_off == 4);
    }
    CHECK(abi.this_loc.kind == Location::Kind::Reg);
    CHECK(abi.this_loc.reg == Reg::ECX);
    CHECK(!abi.this_unused);
    CHECK(abi.cleanup.owner == CleanupOwner::Callee);
    CHECK(abi.cleanup.ret_imm_bytes == 8);
    CHECK(abi.writes == facts.exit_writes);

    FunctionTable table;
    CHECK(insert_entry(&table, kCallerEa, k4d49e0Shape.size(), abi));
    const FunctionEntry* entry = table.find_by_ea(kCallerEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    LeafCodegenResult result;
    Diagnostic gen_diagnostic;
    CHECK(age::engine::codegen::unified_test::generate_unified_function(
        *entry, bytes_span(k4d49e0Shape), table, &result, &gen_diagnostic));
    CHECK(result.declaration ==
          "u32 lift_fn_1_70001000(std::uint8_t* base, u32 this_ptr, u32 a0, "
          "u32 a1);");
    CHECK(result.definition.find("r_ecx = this_ptr;") != std::string::npos);
    CHECK(result.definition.find("return r_eax;") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Caller/target this+stack and pure Reg ECX plans.
// ---------------------------------------------------------------------------
Bytes make_this_stack_caller(guest_ea caller_ea, guest_ea target_ea) {
    Asm a(caller_ea);
    a.emit({0x55});              // push ebp
    a.emit({0x8B, 0xEC});        // mov ebp,esp
    a.mov_ecx_imm(0x1234u);      // define ECX before the call
    a.push_imm32(0x11u);         // a1 (stack_off 4)
    a.push_imm32(0x22u);         // a0 (stack_off 0)
    a.call(target_ea);
    a.emit({0x83, 0xC4, 0x08});  // add esp,8
    a.mov_eax_imm(1u);           // explicit EAX write for ABI exit_writes
    a.emit({0x5D});              // pop ebp
    a.emit({0xC3});              // ret
    return a.code;
}

void test_caller_target_this_stack() {
    // Target: ECX this + two stack args, writes exactly {EAX}.
    const GuestAbi target_abi =
        make_this_stack_abi(2, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0,
                            true);
    FunctionTable table;
    CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
    const Bytes code = make_this_stack_caller(kCallerEa, kTargetAEa);
    GuestAbi caller_abi;
    Diagnostic diagnostic;
    CHECK(insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                               &diagnostic));
    const FunctionEntry* caller = table.find_by_ea(kCallerEa);
    CHECK(caller != nullptr);
    if (caller == nullptr) {
        return;
    }
    CHECK(caller_abi.params_count == 0);  // auto: empty live-in -> NotAParameter
    FunctionAnalysis analysis;
    CHECK(analyze_bytes(code, kCallerEa, &analysis, &diagnostic));
    CHECK(analysis.facts.call_sites.size() == 1);
    CallResolutionInputs resolution_inputs{*caller, analysis, table};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    CHECK(age::engine::codegen::resolve_call_plans(
        resolution_inputs, &plans, &resolution_error));
    CHECK(plans.size() == 1);
    if (plans.size() == 1) {
        CHECK(plans[0].call_ea == kCallerEa + 18u);
        CHECK(plans[0].host_symbol ==
              "age::engine::generated::lift_fn_1_70002000");
        CHECK(plans[0].args.size() == 3);
        if (plans[0].args.size() == 3) {
            CHECK(plans[0].args[0].kind == CallArgSource::Kind::Reg);
            CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
            CHECK(plans[0].args[0].push_ea == 0);
            CHECK(plans[0].args[1].kind == CallArgSource::Kind::Imm32);
            CHECK(plans[0].args[1].imm == 0x22u);
            CHECK(plans[0].args[2].kind == CallArgSource::Kind::Imm32);
            CHECK(plans[0].args[2].imm == 0x11u);
        }
        CHECK(plans[0].args[0].push_ea == 0);
    }
    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plans.data(), plans.size());
    LeafCodegenResult result = sentinel_result();
    Diagnostic gen_diagnostic;
    CHECK(age::engine::codegen::generate_function(
        *caller, analysis, inputs, &result, &gen_diagnostic));
    if (!is_sentinel(result)) {
        CHECK(result.definition.find(
                  "lift_fn_1_70002000(base, r_ecx, 0x00000022u, "
                  "0x00000011u)") != std::string::npos);
    }
}

bool prepare_ecx_setup_caller(const Bytes& code, FunctionTable* table,
                              const FunctionEntry** caller,
                              FunctionAnalysis* analysis,
                              Diagnostic* diagnostic) {
    GuestAbi caller_abi;
    if (!insert_analyzed_root(code, kCallerEa, table, &caller_abi,
                              diagnostic)) {
        return false;
    }
    *caller = table->find_by_ea(kCallerEa);
    if (*caller == nullptr) {
        return false;
    }
    return analyze_bytes(code, kCallerEa, analysis, diagnostic);
}

void test_call_args_across_ecx_setup() {
    // Target: ECX this + one Stack arg, Callee cleanup (ret 4). Caller:
    // push edx; mov ecx,edx; call. The push is collected across the setup.
    {
        const GuestAbi target_abi = make_this_stack_abi(
            1, RegSet::of(Reg::EAX), CleanupOwner::Callee, 4, true);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x12345678u);         // mov edx,0x12345678
        a.emit({0x52});              // push edx (stack_off 0)
        a.emit({0x89, 0xD1});        // mov ecx,edx
        a.call(kTargetAEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.kind == age::engine::codegen::CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Edx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kCallerEa + 8u);
            }
            CHECK(!site.has_cleanup);
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].host_symbol ==
                  "age::engine::generated::lift_fn_1_70002000");
            CHECK(plans[0].args.size() == 2);
            if (plans[0].args.size() == 2) {
                CHECK(plans[0].args[0].kind == CallArgSource::Kind::Reg);
                CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[0].push_ea == 0);
                CHECK(plans[0].args[1].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[1].gpr == Gpr32::Edx);
                CHECK(plans[0].args[1].push_ea == kCallerEa + 8u);
            }
        }
        GenerateInputs inputs;
        inputs.calls = std::span<const CallEmitPlan>(plans.data(),
                                                     plans.size());
        LeafCodegenResult result = sentinel_result();
        Diagnostic gen_diagnostic;
        CHECK(age::engine::codegen::generate_function(
            *caller, analysis, inputs, &result, &gen_diagnostic));
        if (!is_sentinel(result)) {
            CHECK(result.definition.find(
                      "lift_fn_1_70002000(base, r_ecx, r_edx)") !=
                  std::string::npos);
            CHECK(result.definition.find("r_ecx = r_edx;") !=
                  std::string::npos);
        }
    }
    // Target: ECX this + two Stack args, Caller cleanup (ret 0). Caller:
    // push 0x11; push 0x22; mov ecx,edx; call; add esp,8.
    {
        const GuestAbi target_abi = make_this_stack_abi(
            2, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0, true);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x12345678u);         // mov edx,0x12345678
        a.push_imm32(0x11u);         // stack_off 4
        a.push_imm32(0x22u);         // stack_off 0
        a.emit({0x89, 0xD1});        // mov ecx,edx
        a.call(kTargetAEa);
        a.emit({0x83, 0xC4, 0x08});  // add esp,8
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 0x22u);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kCallerEa + 13u);
                CHECK(site.args[1].kind ==
                      age::engine::codegen::CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x11u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kCallerEa + 8u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == kCallerEa + 25u);
            CHECK(site.cleanup_bytes == 8u);
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].args.size() == 3);
            if (plans[0].args.size() == 3) {
                CHECK(plans[0].args[0].kind == CallArgSource::Kind::Reg);
                CHECK(plans[0].args[1].kind == CallArgSource::Kind::Imm32);
                CHECK(plans[0].args[1].imm == 0x22u);
                CHECK(plans[0].args[2].kind == CallArgSource::Kind::Imm32);
                CHECK(plans[0].args[2].imm == 0x11u);
            }
        }
        GenerateInputs inputs;
        inputs.calls = std::span<const CallEmitPlan>(plans.data(),
                                                     plans.size());
        LeafCodegenResult result = sentinel_result();
        Diagnostic gen_diagnostic;
        CHECK(age::engine::codegen::generate_function(
            *caller, analysis, inputs, &result, &gen_diagnostic));
        if (!is_sentinel(result)) {
            CHECK(result.definition.find(
                      "lift_fn_1_70002000(base, r_ecx, 0x00000022u, "
                      "0x00000011u)") != std::string::npos);
        }
    }
    // Negative: target L=0 (pure this) but the caller pushes an extra arg.
    // The cross-setup collection is real, so the resolver rejects ArgsShape
    // instead of silently accepting zero args.
    {
        const GuestAbi target_abi = make_this_stack_abi(
            0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0, true);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x12345678u);         // mov edx,0x12345678
        a.emit({0x52});              // push edx
        a.emit({0x89, 0xD1});        // mov ecx,edx
        a.call(kTargetAEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(!age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(resolution_error.kind == CallResolutionError::Kind::ArgsShape);
        CHECK(resolution_error.call_ea == kCallerEa + 11u);
        CHECK(resolution_error.target_ea == kTargetAEa);
    }
    // Negative: target uses Callee cleanup (ret 4) but the caller immediately
    // adds esp,4 after the call -> CleanupMismatch.
    {
        const GuestAbi target_abi = make_this_stack_abi(
            1, RegSet::of(Reg::EAX), CleanupOwner::Callee, 4, true);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x12345678u);         // mov edx,0x12345678
        a.emit({0x52});              // push edx
        a.emit({0x89, 0xD1});        // mov ecx,edx
        a.call(kTargetAEa);
        a.emit({0x83, 0xC4, 0x04});  // add esp,4 (wrong for Callee ret 4)
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.args_across_ecx_setup);
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_bytes == 4u);
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(!age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(resolution_error.kind ==
              CallResolutionError::Kind::CleanupMismatch);
        CHECK(resolution_error.call_ea == kCallerEa + 11u);
        CHECK(resolution_error.target_ea == kTargetAEa);
    }
    // Negative: a pure-Stack Direct target (no Reg ECX) with pushes exactly
    // matching target L must still be rejected by the thiscall shape guard,
    // not merely by the exact-L check.
    {
        const GuestAbi target_abi =
            make_stack_abi(1, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0xBE});
        a.le32(0x12345678u);         // mov esi,0x12345678
        a.push_imm32(0x22u);         // push arg (stack_off 0, matches L=4)
        a.emit({0x89, 0xF1});        // mov ecx,esi
        a.call(kTargetAEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 0x22u);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kCallerEa + 8u);
            }
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(!age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(resolution_error.kind == CallResolutionError::Kind::ArgsShape);
        CHECK(resolution_error.call_ea == kCallerEa + 15u);
        CHECK(resolution_error.target_ea == kTargetAEa);
        CHECK(resolution_error.reason.find("thiscall target") !=
              std::string::npos);
    }
}

void test_call_args_across_ecx_memory_setup() {
    // Target: ECX this + two Stack args, Caller cleanup (ret 0), writes {EAX}.
    // Caller: standard EBP frame saving EBX; push 0x22; push ebx;
    // mov ecx,[abs32]; call; add esp,8; ...
    {
        const GuestAbi target_abi =
            make_this_stack_abi(2, RegSet::of(Reg::EAX), CleanupOwner::Caller,
                                0, true);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0x53});              // push ebx (prologue save)
        a.emit({0xBB});
        a.le32(0x1234u);             // mov ebx,0x1234 (define the push arg)
        a.push_imm32(0x22u);         // push 0x22 (stack_off 4)
        a.emit({0x53});              // push ebx (stack_off 0)
        a.emit({0x8B, 0x0D});
        a.le32(0x12345678u);         // mov ecx,[abs32]
        a.call(kTargetAEa);
        a.emit({0x83, 0xC4, 0x08});  // add esp,8
        a.mov_eax_imm(1u);
        a.emit({0x5B});              // pop ebx
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kCallerEa + 21u);
            CHECK(site.kind ==
                  age::engine::codegen::CallTargetKind::Direct);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ebx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kCallerEa + 14u);
                CHECK(site.args[1].kind ==
                      age::engine::codegen::CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x22u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kCallerEa + 9u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == kCallerEa + 26u);
            CHECK(site.cleanup_bytes == 8u);
        }
        const auto* setup = find_insn(analysis, kCallerEa + 15u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == age::engine::codegen::Op::Mov);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure ==
                  age::engine::codegen::StructuralKind::None);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind ==
                      age::engine::codegen::ValidatedMemKind::Absolute);
                CHECK(setup->mem->width_bits == 32);
                CHECK(setup->mem->read && !setup->mem->write);
            }
            CHECK(setup->regs.size() == 1);
            if (setup->regs.size() == 1) {
                CHECK(setup->regs[0].gpr == Gpr32::Ecx);
                CHECK(setup->regs[0].width_bits == 32);
                CHECK(setup->regs[0].byte_offset == 0);
                CHECK(!setup->regs[0].read && setup->regs[0].write);
            }
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].call_ea == kCallerEa + 21u);
            CHECK(plans[0].host_symbol ==
                  "age::engine::generated::lift_fn_1_70002000");
            CHECK(plans[0].args.size() == 3);
            if (plans[0].args.size() == 3) {
                CHECK(plans[0].args[0].kind ==
                      CallArgSource::Kind::Reg);
                CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[0].push_ea == 0);
                CHECK(plans[0].args[1].kind ==
                      CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[1].gpr == Gpr32::Ebx);
                CHECK(plans[0].args[1].push_ea == kCallerEa + 14u);
                CHECK(plans[0].args[2].kind ==
                      CallArgSource::Kind::Imm32);
                CHECK(plans[0].args[2].imm == 0x22u);
                CHECK(plans[0].args[2].push_ea == kCallerEa + 9u);
            }
        }
        // Full generation with an absolute memory read may still fail closed
        // outside this slice; do not assert success here.
    }
    // Same shape with `lea ecx,[ebp-4]` as the setup.
    {
        const GuestAbi target_abi =
            make_this_stack_abi(2, RegSet::of(Reg::EAX), CleanupOwner::Caller,
                                0, true);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0x53});              // push ebx (prologue save)
        a.emit({0xBB});
        a.le32(0x1234u);             // mov ebx,0x1234 (define the push arg)
        a.push_imm32(0x22u);         // push 0x22 (stack_off 4)
        a.emit({0x53});              // push ebx (stack_off 0)
        a.emit({0x8D, 0x4D, 0xFC});  // lea ecx,[ebp-4]
        a.call(kTargetAEa);
        a.emit({0x83, 0xC4, 0x08});  // add esp,8
        a.mov_eax_imm(1u);
        a.emit({0x5B});              // pop ebx
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kCallerEa + 18u);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 2);
            if (site.args.size() == 2) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ebx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kCallerEa + 14u);
                CHECK(site.args[1].kind ==
                      age::engine::codegen::CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x22u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kCallerEa + 9u);
            }
        }
        const auto* setup = find_insn(analysis, kCallerEa + 15u);
        CHECK(setup != nullptr);
        if (setup != nullptr) {
            CHECK(setup->insn.op == age::engine::codegen::Op::Lea);
            CHECK(setup->role == age::engine::codegen::InsnRole::Direct);
            CHECK(setup->structure ==
                  age::engine::codegen::StructuralKind::None);
            CHECK(setup->is_lea && setup->lea_dst == Gpr32::Ecx);
            CHECK(setup->mem.has_value());
            if (setup->mem.has_value()) {
                CHECK(setup->mem->kind ==
                      age::engine::codegen::ValidatedMemKind::StackLocal);
                CHECK(setup->mem->is_lea_address);
                CHECK(!setup->mem->read && !setup->mem->write);
            }
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].call_ea == kCallerEa + 18u);
            CHECK(plans[0].args.size() == 3);
            if (plans[0].args.size() == 3) {
                CHECK(plans[0].args[0].kind ==
                      CallArgSource::Kind::Reg);
                CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[0].push_ea == 0);
                CHECK(plans[0].args[1].kind ==
                      CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[1].gpr == Gpr32::Ebx);
                CHECK(plans[0].args[1].push_ea == kCallerEa + 14u);
                CHECK(plans[0].args[2].kind ==
                      CallArgSource::Kind::Imm32);
                CHECK(plans[0].args[2].imm == 0x22u);
                CHECK(plans[0].args[2].push_ea == kCallerEa + 9u);
            }
        }
    }
}

void test_call_args_across_value_computation() {
    auto make_lea_caller = [](guest_ea ea) {
        Asm a(ea);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.mov_eax_imm(1u);
        a.emit({0xBF});
        a.le32(2u);
        a.emit({0x50});              // push eax
        a.emit({0x57});              // push edi
        a.push_imm32(0x100u);        // push 100h
        a.emit({0x8D, 0x4D, 0xFC});  // lea ecx,[ebp-4]
        a.emit({0x51});              // push ecx
        a.call(kTargetAEa);
        a.emit({0x83, 0xC4, 0x10});  // add esp,16
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        return a.code;
    };
    // Positive: cdecl target with four stack params (L=16). The value-compute
    // collection must not trigger the this-setup thiscall/import guard; the
    // target has no Reg ECX. The LEA-bearing complete generation still fails
    // at P6 (Lea/function_emit), which is outside this slice.
    {
        const GuestAbi target_abi =
            make_stack_abi(4, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
        CHECK(target_abi.params.size() == 4);
        if (target_abi.params.size() == 4) {
            CHECK(target_abi.params[0].loc.kind == Location::Kind::Stack);
        }
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        const Bytes code = make_lea_caller(kCallerEa);
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kCallerEa + 24u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 4);
            if (site.args.size() == 4) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].stack_off == 0u);
                CHECK(site.args[0].source_ea == kCallerEa + 23u);
                CHECK(site.args[1].kind ==
                      age::engine::codegen::CallArgFact::Kind::Imm32);
                CHECK(site.args[1].imm == 0x100u);
                CHECK(site.args[1].stack_off == 4u);
                CHECK(site.args[1].source_ea == kCallerEa + 15u);
                CHECK(site.args[2].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[2].gpr == Gpr32::Edi);
                CHECK(site.args[2].stack_off == 8u);
                CHECK(site.args[2].source_ea == kCallerEa + 14u);
                CHECK(site.args[3].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[3].gpr == Gpr32::Eax);
                CHECK(site.args[3].stack_off == 12u);
                CHECK(site.args[3].source_ea == kCallerEa + 13u);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_ea == kCallerEa + 29u);
            CHECK(site.cleanup_bytes == 16u);
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].host_symbol ==
                  "age::engine::generated::lift_fn_1_70002000");
            CHECK(plans[0].args.size() == 4);
            if (plans[0].args.size() == 4) {
                CHECK(plans[0].args[0].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[0].push_ea == kCallerEa + 23u);
                CHECK(plans[0].args[1].kind == CallArgSource::Kind::Imm32);
                CHECK(plans[0].args[1].imm == 0x100u);
                CHECK(plans[0].args[1].push_ea == kCallerEa + 15u);
                CHECK(plans[0].args[2].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[2].gpr == Gpr32::Edi);
                CHECK(plans[0].args[2].push_ea == kCallerEa + 14u);
                CHECK(plans[0].args[3].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[3].gpr == Gpr32::Eax);
                CHECK(plans[0].args[3].push_ea == kCallerEa + 13u);
            }
        }
        GenerateInputs inputs;
        inputs.calls = std::span<const CallEmitPlan>(plans.data(),
                                                     plans.size());
        // The caller LEA forms the address of the local at [ebp-4]; a covering
        // FramePlan satisfies the frame gate so the run reaches the P6 LEA
        // emitter-support rejection (the LEA emission gap is outside this
        // slice).
        FramePlan frame_plan;
        frame_plan.function_ea = kCallerEa;
        frame_plan.extent.lo = -16;
        frame_plan.extent.hi = 0;
        frame_plan.handle_offset = 16;
        frame_plan.host_frame_bytes = 16;
        FrameSlot lea_slot;
        lea_slot.ebp_disp = -4;
        lea_slot.size_bytes = 4;
        lea_slot.kind = FrameSlotKind::Materialized;
        lea_slot.purpose = FrameSlotPurpose::AddressTakenLocal;
        frame_plan.materialized.push_back(lea_slot);
        inputs.frame_plan = &frame_plan;
        LeafCodegenResult result = sentinel_result();
        Diagnostic gen_diagnostic;
        CHECK(!age::engine::codegen::generate_function(
            *caller, analysis, inputs, &result, &gen_diagnostic));
        CHECK(gen_diagnostic.code == "gen.form_unsupported");
        CHECK(gen_diagnostic.form.has_value() &&
              *gen_diagnostic.form == "function_emit");
        CHECK(gen_diagnostic.reason.find("LEA") != std::string::npos);
        CHECK(gen_diagnostic.insn_ea ==
              std::optional<guest_ea>(kCallerEa + 20u));
        CHECK(is_sentinel(result));
    }
    // Negative: target L=12 and L=20 with the observed four pushes are
    // ArgsShape, not silently accepted/truncated by the cdecl path.
    for (const std::size_t stack_params : {std::size_t{3}, std::size_t{5}}) {
        const GuestAbi target_abi = make_stack_abi(
            stack_params, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        const Bytes code = make_lea_caller(kCallerEa);
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 4);
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(!age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(resolution_error.kind == CallResolutionError::Kind::ArgsShape);
        CHECK(resolution_error.call_ea == kCallerEa + 24u);
        CHECK(resolution_error.target_ea == kTargetAEa);
    }
    // Positive: non-LEA value computation (mov ecx,imm) keeps the full
    // generate_function path green with four cdecl stack arguments; the
    // compute node stays in the generated body.
    {
        const GuestAbi target_abi =
            make_stack_abi(4, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.mov_eax_imm(1u);
        a.emit({0xBF});
        a.le32(2u);
        a.emit({0x50});              // push eax
        a.emit({0x57});              // push edi
        a.push_imm32(0x100u);        // push 100h
        a.mov_ecx_imm(0x22u);        // value computation for ECX
        a.emit({0x51});              // push ecx
        a.call(kTargetAEa);
        a.emit({0x83, 0xC4, 0x10});  // add esp,16
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        const Bytes code = a.code;
        Diagnostic diagnostic;
        FunctionAnalysis analysis;
        const FunctionEntry* caller = nullptr;
        CHECK(prepare_ecx_setup_caller(code, &table, &caller, &analysis,
                                       &diagnostic));
        if (caller == nullptr) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() == 1) {
            const auto& site = analysis.facts.call_sites[0];
            CHECK(site.ea == kCallerEa + 26u);
            CHECK(site.args_across_value_computation);
            CHECK(!site.args_across_ecx_setup);
            CHECK(site.args.size() == 4);
            if (site.args.size() == 4) {
                CHECK(site.args[0].kind ==
                      age::engine::codegen::CallArgFact::Kind::Gpr);
                CHECK(site.args[0].gpr == Gpr32::Ecx);
                CHECK(site.args[0].source_ea == kCallerEa + 25u);
                CHECK(site.args[1].imm == 0x100u);
                CHECK(site.args[2].gpr == Gpr32::Edi);
                CHECK(site.args[3].gpr == Gpr32::Eax);
            }
            CHECK(site.has_cleanup);
            CHECK(site.cleanup_bytes == 16u);
        }
        CallResolutionInputs resolution_inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution_inputs, &plans, &resolution_error));
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].args.size() == 4);
            if (plans[0].args.size() == 4) {
                CHECK(plans[0].args[0].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[1].kind == CallArgSource::Kind::Imm32);
                CHECK(plans[0].args[1].imm == 0x100u);
                CHECK(plans[0].args[2].gpr == Gpr32::Edi);
                CHECK(plans[0].args[3].gpr == Gpr32::Eax);
            }
        }
        GenerateInputs inputs;
        inputs.calls = std::span<const CallEmitPlan>(plans.data(),
                                                     plans.size());
        LeafCodegenResult result = sentinel_result();
        Diagnostic gen_diagnostic;
        CHECK(age::engine::codegen::generate_function(
            *caller, analysis, inputs, &result, &gen_diagnostic));
        if (!is_sentinel(result)) {
            CHECK(result.definition.find(
                      "lift_fn_1_70002000(base, r_ecx, 0x00000100u, r_edi, "
                      "r_eax)") != std::string::npos);
            CHECK(result.definition.find("r_ecx = 0x00000022u;") !=
                  std::string::npos);
            CHECK(result.definition.find("r_edi = 0x00000002u;") !=
                  std::string::npos);
        }
    }
}

// Restricted frameless caller: entry save pushes, call setup across an LEA
// value computation, call-adjacent add esp cleanup and restore pops. The call
// plan resolves against a synthetic 2-stack-parameter Caller-cleanup target
// (writes {EAX,ECX,EDX}). Full generation is intentionally not asserted here
// (LEA/memory-lhs can still fail closed in P6/P7).
void test_frameless_caller_call_plan() {
    const GuestAbi target_abi = make_stack_abi(
        2, RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX),
        CleanupOwner::Caller, 0);
    FunctionTable table;
    CHECK(insert_entry(&table, kTargetAEa, 4, target_abi));

    Asm a(kCallerEa);
    a.emit({0x56});              // push esi (entry save)
    a.emit({0x57});              // push edi (entry save)
    a.emit({0x8B, 0xF9});        // mov edi,ecx
    a.emit({0x8D, 0x77, 0x10});  // lea esi,[edi+10h]
    a.emit({0x56});              // push esi (call arg)
    a.emit({0x6A, 0x04});        // push 4
    a.call(kTargetAEa);          // direct call to the synthetic target
    a.emit({0x83, 0xC4, 0x08});  // add esp,8
    a.emit({0x5F});              // pop edi
    a.emit({0x5E});              // pop esi
    a.emit({0xC3});              // ret
    const Bytes code = a.code;

    GuestAbi caller_abi;
    Diagnostic diagnostic;
    CHECK(insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                               &diagnostic));
    const FunctionEntry* caller = table.find_by_ea(kCallerEa);
    CHECK(caller != nullptr);
    if (caller == nullptr) {
        return;
    }
    FunctionAnalysis analysis;
    CHECK(analyze_bytes(code, kCallerEa, &analysis, &diagnostic));
    const auto& facts = analysis.facts;
    CHECK(facts.stack_base_model == StackBaseModel::NoStackAccess);
    CHECK(!facts.frame_unknown);
    CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(facts.saved_restored.size() == 2);
    CHECK(facts.call_sites.size() == 1);
    CallResolutionInputs resolution_inputs{*caller, analysis, table};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    CHECK(age::engine::codegen::resolve_call_plans(
        resolution_inputs, &plans, &resolution_error));
    CHECK(plans.size() == 1);
    if (plans.size() == 1) {
        CHECK(plans[0].call_ea == kCallerEa + 10u);
        CHECK(plans[0].args.size() == 2);
        if (plans[0].args.size() == 2) {
            CHECK(plans[0].args[0].kind == CallArgSource::Kind::Imm32);
            CHECK(plans[0].args[0].imm == 4u);
            CHECK(plans[0].args[1].kind == CallArgSource::Kind::Gpr);
            CHECK(plans[0].args[1].gpr == Gpr32::Esi);
        }
    }
}

void test_early_push_pending_resolution() {
    const GuestAbi target_a =
        make_this_stack_abi(0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0,
                            true);
    const GuestAbi target_b =
        make_stack_abi(2, RegSet::of(Reg::EAX), CleanupOwner::Callee, 8);
    auto make_table = [&](FunctionTable* table) {
        CHECK(insert_entry(table, kTargetAEa, 4, target_a));
        CHECK(insert_entry(table, kTargetBEa, 4, target_b));
    };

    // Positive: thiscall A(L=0) + pure Stack B(L=8). The early immediate push
    // is a candidate of A but A consumes no stack slots, so it stays pending
    // and B consumes [own, early] in stack order.
    {
        FunctionTable table;
        make_table(&table);
        Asm a(kCallerEa);
        a.emit({0x55, 0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x1234u);  // mov edx,0x1234
        const guest_ea early_push_ea = a.ea();
        a.push_imm32(0x11111111u);
        a.emit({0x89, 0xD1});  // mov ecx,edx
        const guest_ea call_a_ea = a.ea();
        a.call(kTargetAEa);
        const guest_ea own_push_ea = a.ea();
        a.push_imm32(0x22222222u);
        const guest_ea call_b_ea = a.ea();
        a.call(kTargetBEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D, 0xC3});
        const Bytes code = a.code;

        GuestAbi caller_abi;
        Diagnostic diagnostic;
        CHECK(insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                                   &diagnostic));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return;
        }
        FunctionAnalysis analysis;
        CHECK(analyze_bytes(code, kCallerEa, &analysis, &diagnostic));
        CHECK(analysis.facts.call_sites.size() == 2);
        if (analysis.facts.call_sites.size() == 2) {
            const CallSiteFact& a_site = analysis.facts.call_sites[0];
            CHECK(a_site.ea == call_a_ea);
            CHECK(a_site.kind == CallTargetKind::Direct);
            CHECK(a_site.target_ea == kTargetAEa);
            CHECK(a_site.args_across_ecx_setup);
            CHECK(a_site.args.size() == 1);
            if (a_site.args.size() == 1) {
                CHECK(a_site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(a_site.args[0].imm == 0x11111111u);
                CHECK(a_site.args[0].source_ea == early_push_ea);
            }
            const CallSiteFact& b_site = analysis.facts.call_sites[1];
            CHECK(b_site.ea == call_b_ea);
            CHECK(b_site.kind == CallTargetKind::Direct);
            CHECK(b_site.target_ea == kTargetBEa);
            CHECK(b_site.args.size() == 1);
            if (b_site.args.size() == 1) {
                CHECK(b_site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(b_site.args[0].imm == 0x22222222u);
                CHECK(b_site.args[0].source_ea == own_push_ea);
            }
        }
        CallResolutionInputs inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            inputs, &plans, &resolution_error));
        CHECK(plans.size() == 2);
        if (plans.size() == 2) {
            CHECK(plans[0].call_ea == call_a_ea);
            CHECK(plans[0].host_symbol ==
                  "age::engine::generated::lift_fn_1_70002000");
            CHECK(plans[0].args.size() == 1);
            if (plans[0].args.size() == 1) {
                CHECK(plans[0].args[0].kind == CallArgSource::Kind::Reg);
                CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[0].push_ea == 0u);
            }
            CHECK(plans[1].call_ea == call_b_ea);
            CHECK(plans[1].host_symbol ==
                  "age::engine::generated::lift_fn_1_70003000");
            CHECK(plans[1].args.size() == 2);
            if (plans[1].args.size() == 2) {
                CHECK(plans[1].args[0].kind == CallArgSource::Kind::Imm32);
                CHECK(plans[1].args[0].imm == 0x22222222u);
                CHECK(plans[1].args[0].push_ea == own_push_ea);
                CHECK(plans[1].args[1].kind == CallArgSource::Kind::Imm32);
                CHECK(plans[1].args[1].imm == 0x11111111u);
                CHECK(plans[1].args[1].push_ea == early_push_ea);
            }
        }
    }

    // Negative: no later consumer; the pending early push reaches the end of
    // its basic block and fails closed.
    {
        FunctionTable table;
        make_table(&table);
        Asm a(kCallerEa);
        a.emit({0x55, 0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x1234u);
        a.push_imm32(0x11111111u);
        a.emit({0x89, 0xD1});
        const guest_ea call_a_ea = a.ea();
        a.call(kTargetAEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D, 0xC3});
        const Bytes code = a.code;
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        if (insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                                 &diagnostic)) {
            const FunctionEntry* caller = table.find_by_ea(kCallerEa);
            FunctionAnalysis analysis;
            if (caller != nullptr &&
                analyze_bytes(code, kCallerEa, &analysis, &diagnostic)) {
                CallResolutionInputs inputs{*caller, analysis, table};
                std::vector<CallEmitPlan> plans;
                CallResolutionError resolution_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    inputs, &plans, &resolution_error));
                CHECK(resolution_error.kind ==
                      CallResolutionError::Kind::ArgsShape);
                CHECK(resolution_error.call_ea == call_a_ea);
                CHECK(resolution_error.target_ea == kTargetAEa);
            } else {
                CHECK(false);
            }
        } else {
            CHECK(false);
        }
    }

    // Negative: an early Gpr push may not cross a call; the later call's
    // consumption fails closed instead of reading the call-point register.
    {
        FunctionTable table;
        make_table(&table);
        Asm a(kCallerEa);
        a.emit({0x55, 0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x1234u);
        a.mov_eax_imm(0x55u);
        a.emit({0x50});  // push eax (early Gpr)
        a.emit({0x89, 0xD1});
        a.call(kTargetAEa);
        a.push_imm32(0x22222222u);
        const guest_ea call_b_ea = a.ea();
        a.call(kTargetBEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D, 0xC3});
        const Bytes code = a.code;
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        if (insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                                 &diagnostic)) {
            const FunctionEntry* caller = table.find_by_ea(kCallerEa);
            FunctionAnalysis analysis;
            if (caller != nullptr &&
                analyze_bytes(code, kCallerEa, &analysis, &diagnostic)) {
                CallResolutionInputs inputs{*caller, analysis, table};
                std::vector<CallEmitPlan> plans;
                CallResolutionError resolution_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    inputs, &plans, &resolution_error));
                CHECK(resolution_error.kind ==
                      CallResolutionError::Kind::ArgsShape);
                CHECK(resolution_error.call_ea == call_b_ea);
                CHECK(resolution_error.target_ea == kTargetBEa);
            } else {
                CHECK(false);
            }
        } else {
            CHECK(false);
        }
    }

    // Negative: pending is not carried across a branch/block boundary.
    {
        FunctionTable table;
        make_table(&table);
        Asm a(kCallerEa);
        a.emit({0x55, 0x8B, 0xEC});
        a.emit({0xBA});
        a.le32(0x1234u);
        a.push_imm32(0x11111111u);
        a.emit({0x89, 0xD1});
        a.call(kTargetAEa);
        a.emit({0xEB, 0x00});  // jmp next (block boundary)
        a.push_imm32(0x22222222u);
        a.call(kTargetBEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D, 0xC3});
        const Bytes code = a.code;
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        if (insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                                 &diagnostic)) {
            const FunctionEntry* caller = table.find_by_ea(kCallerEa);
            FunctionAnalysis analysis;
            if (caller != nullptr &&
                analyze_bytes(code, kCallerEa, &analysis, &diagnostic)) {
                CallResolutionInputs inputs{*caller, analysis, table};
                std::vector<CallEmitPlan> plans;
                CallResolutionError resolution_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    inputs, &plans, &resolution_error));
                CHECK(resolution_error.kind ==
                      CallResolutionError::Kind::ArgsShape);
            } else {
                CHECK(false);
            }
        } else {
            CHECK(false);
        }
    }

    // Negative: a non-adjacent stack adjustment while pending is non-empty
    // (add/sub esp, pop, leave, mov esp) fails closed.
    {
        struct BarrierCase {
            const char* label;
            std::initializer_list<u8> barrier;
        };
        const BarrierCase cases[] = {
            {"add esp,4", {0x83, 0xC4, 0x04}},
            {"sub esp,4", {0x83, 0xEC, 0x04}},
            {"pop ebp", {0x5D}},
            {"leave", {0xC9}},
            {"mov esp,ebp", {0x8B, 0xE5}},
        };
        for (const BarrierCase& barrier_case : cases) {
            FunctionTable table;
            make_table(&table);
            Asm a(kCallerEa);
            a.emit({0x55, 0x8B, 0xEC});
            a.emit({0xBA});
            a.le32(0x1234u);
            a.push_imm32(0x11111111u);
            a.emit({0x89, 0xD1});
            a.call(kTargetAEa);
            a.emit({0x90});  // keep the adjustment non-adjacent to the call
            a.emit(barrier_case.barrier);
            if (barrier_case.label == std::string("add esp,4") ||
                barrier_case.label == std::string("sub esp,4") ||
                barrier_case.label == std::string("mov esp,ebp")) {
                a.emit({0x5D});  // pop ebp: keep a complete standard epilogue
            }
            a.emit({0xC3});
            const Bytes code = a.code;
            GuestAbi caller_abi;
            Diagnostic diagnostic;
            if (insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                                     &diagnostic)) {
                const FunctionEntry* caller = table.find_by_ea(kCallerEa);
                FunctionAnalysis analysis;
                if (caller != nullptr &&
                    analyze_bytes(code, kCallerEa, &analysis, &diagnostic)) {
                    CallResolutionInputs inputs{*caller, analysis, table};
                    std::vector<CallEmitPlan> plans;
                    CallResolutionError resolution_error;
                    CHECK(!age::engine::codegen::resolve_call_plans(
                        inputs, &plans, &resolution_error));
                    CHECK(resolution_error.kind ==
                          CallResolutionError::Kind::ArgsShape);
                } else {
                    std::fprintf(stderr,
                                 "early-push barrier fixture failed to "
                                 "analyze: %s\n",
                                 barrier_case.label);
                    CHECK(false);
                }
            } else {
                std::fprintf(stderr,
                             "early-push barrier root failed to analyze: %s\n",
                             barrier_case.label);
                CHECK(false);
            }
        }
    }

    // Negative: barriers with a later consumer call in the same block. These
    // fail at the barrier itself, not merely because the pending push reaches
    // the block end.
    {
        auto expect_barrier_failure =
            [&](const Bytes& code, guest_ea origin_call_ea,
                const char* label) {
                FunctionTable table;
                make_table(&table);
                GuestAbi caller_abi;
                Diagnostic diagnostic;
                if (!insert_analyzed_root(code, kCallerEa, &table,
                                          &caller_abi, &diagnostic)) {
                    std::fprintf(stderr,
                                 "early-push barrier root failed to analyze: "
                                 "%s (%s/%s: %s)\n",
                                 label, diagnostic.code.c_str(),
                                 diagnostic.form.value_or("").c_str(),
                                 diagnostic.reason.c_str());
                    CHECK(false);
                    return;
                }
                const FunctionEntry* caller = table.find_by_ea(kCallerEa);
                FunctionAnalysis analysis;
                if (caller == nullptr ||
                    !analyze_bytes(code, kCallerEa, &analysis, &diagnostic)) {
                    std::fprintf(stderr,
                                 "early-push barrier fixture failed to "
                                 "analyze: %s (%s/%s: %s)\n",
                                 label, diagnostic.code.c_str(),
                                 diagnostic.form.value_or("").c_str(),
                                 diagnostic.reason.c_str());
                    CHECK(false);
                    return;
                }
                CallResolutionInputs inputs{*caller, analysis, table};
                std::vector<CallEmitPlan> plans;
                CallResolutionError resolution_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    inputs, &plans, &resolution_error));
                CHECK(resolution_error.kind ==
                      CallResolutionError::Kind::ArgsShape);
                CHECK(resolution_error.call_ea == origin_call_ea);
                CHECK(resolution_error.target_ea == kTargetAEa);
            };
        auto finish_with_b = [](Asm& a) {
            a.push_imm32(0x22222222u);
            a.call(kTargetBEa);
            a.mov_eax_imm(1u);
            a.emit({0x5D, 0xC3});
        };
        const std::initializer_list<u8> adjustments[] = {
            {0x83, 0xC4, 0x04}, {0x83, 0xEC, 0x04}};
        for (const std::initializer_list<u8>& adjustment : adjustments) {
            Asm a(kCallerEa);
            a.emit({0x55, 0x8B, 0xEC});
            a.emit({0xBA});
            a.le32(0x1234u);
            a.push_imm32(0x11111111u);
            a.emit({0x89, 0xD1});
            const guest_ea call_a_ea = a.ea();
            a.call(kTargetAEa);
            a.emit({0x90});
            a.emit(adjustment);
            finish_with_b(a);
            expect_barrier_failure(a.code, call_a_ea,
                                   "add/sub esp then consumer call");
        }
        {
            Asm a(kCallerEa);
            a.emit({0x55, 0x8B, 0xEC});
            a.emit({0xBA});
            a.le32(0x1234u);
            a.push_imm32(0x11111111u);
            a.emit({0x89, 0xD1});
            const guest_ea call_a_ea = a.ea();
            a.call(kTargetAEa);
            a.emit({0xC7, 0x45, 0xFC, 0xEF, 0xBE, 0xAD, 0xDE});
            finish_with_b(a);
            expect_barrier_failure(a.code, call_a_ea,
                                   "memory write then consumer call");
        }
        {
            Asm a(kCallerEa);
            a.emit({0x55, 0x8B, 0xEC, 0x53});  // prologue save ebx
            a.emit({0xBB});
            a.le32(0x5555u);  // define ebx so the entry live-in is empty
            a.emit({0xBA});
            a.le32(0x1234u);
            a.push_imm32(0x11111111u);
            a.emit({0x89, 0xD1});
            const guest_ea call_a_ea = a.ea();
            a.call(kTargetAEa);
            a.emit({0x53, 0x90});  // body save/temp push then nop
            a.push_imm32(0x22222222u);
            a.call(kTargetBEa);
            a.mov_eax_imm(1u);
            a.emit({0x5B, 0x5D, 0xC3});
            expect_barrier_failure(a.code, call_a_ea,
                                   "body save push then consumer call");
        }
        {
            Asm a(kCallerEa);
            a.emit({0x55, 0x8B, 0xEC, 0x53});  // prologue save ebx
            a.emit({0xBB});
            a.le32(0x5555u);  // define ebx so the entry live-in is empty
            a.emit({0xBA});
            a.le32(0x1234u);
            a.push_imm32(0x11111111u);
            a.emit({0x89, 0xD1});
            const guest_ea call_a_ea = a.ea();
            a.call(kTargetAEa);
            a.emit({0x5B});  // pop ebx restore
            a.push_imm32(0x22222222u);
            a.call(kTargetBEa);
            a.mov_eax_imm(1u);
            a.emit({0x5D, 0xC3});
            expect_barrier_failure(a.code, call_a_ea,
                                   "pop cb restore then consumer call");
        }
    }
}

void test_pure_reg_ecx_target() {
    // Explicit single-ECX Reg parameter (no stack, is_this=false) is accepted
    // as a target shape; plan is just [Reg ECX].
    const GuestAbi target_abi =
        make_this_stack_abi(0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0,
                            false);
    FunctionTable table;
    CHECK(insert_entry(&table, kTargetBEa, 4, target_abi));
    Asm a(kCallerEa);
    a.emit({0x55});
    a.emit({0x8B, 0xEC});
    a.mov_ecx_imm(0x1234u);
    a.call(kTargetBEa);
    a.mov_eax_imm(1u);
    a.emit({0x5D});
    a.emit({0xC3});
    const Bytes code = a.code;
    GuestAbi caller_abi;
    Diagnostic diagnostic;
    CHECK(insert_analyzed_root(code, kCallerEa, &table, &caller_abi,
                               &diagnostic));
    const FunctionEntry* caller = table.find_by_ea(kCallerEa);
    CHECK(caller != nullptr);
    if (caller == nullptr) {
        return;
    }
    FunctionAnalysis analysis;
    CHECK(analyze_bytes(code, kCallerEa, &analysis, &diagnostic));
    CallResolutionInputs resolution_inputs{*caller, analysis, table};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    CHECK(age::engine::codegen::resolve_call_plans(
        resolution_inputs, &plans, &resolution_error));
    CHECK(plans.size() == 1);
    if (plans.size() == 1) {
        CHECK(plans[0].args.size() == 1);
        if (plans[0].args.size() == 1) {
            CHECK(plans[0].args[0].kind == CallArgSource::Kind::Reg);
            CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
            CHECK(plans[0].args[0].push_ea == 0);
        }
    }
    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plans.data(), plans.size());
    LeafCodegenResult result = sentinel_result();
    Diagnostic gen_diagnostic;
    CHECK(age::engine::codegen::generate_function(
        *caller, analysis, inputs, &result, &gen_diagnostic));
    CHECK(result.definition.find("lift_fn_1_70003000(base, r_ecx)") !=
          std::string::npos);

    // Auto on {ECX} facts still selects ThisParameter; the explicit fixed
    // RegisterParameter ABI is what yields the non-this Reg shape above.
    FunctionAnalysis leaf_analysis;
    CHECK(analyze_bytes(k48e630Shape, kLeafEa, &leaf_analysis, &diagnostic));
    const AbiFacts leaf_facts =
        age::engine::codegen::abi_facts_from_analysis(leaf_analysis);
    EcxRole role = EcxRole::NotAParameter;
    CHECK(age::engine::abi::select_ecx_role_from_facts(
        leaf_facts, kLeafEa, &role, &diagnostic));
    CHECK(role == EcxRole::ThisParameter);
    GuestAbi fixed_abi;
    Diagnostic fixed_diagnostic;
    CHECK(age::engine::abi::infer_generic_abi_from_facts(
        leaf_facts, kLeafEa, EcxRolePolicy::Fixed,
        EcxRole::RegisterParameter, &fixed_abi, &fixed_diagnostic));
    CHECK(fixed_abi.params_count == 1);
    if (fixed_abi.params.size() == 1) {
        CHECK(fixed_abi.params[0].loc.kind == Location::Kind::Reg);
        CHECK(fixed_abi.params[0].loc.reg == Reg::ECX);
        CHECK(!fixed_abi.params[0].is_this);
    }
    CHECK(fixed_abi.this_loc.kind == Location::Kind::None);
}

// ---------------------------------------------------------------------------
// F2a call-argument validation + clobber facts.
// ---------------------------------------------------------------------------
void check_call_arg_failure(const Bytes& code, const GuestAbi& target_a_abi,
                            const GuestAbi& target_b_abi, guest_ea target_transfer,
                            const char* label, bool use_target_a) {
    FunctionTable table;
    if (use_target_a) {
        CHECK(insert_entry(&table, kTargetAEa, 4, target_a_abi));
    }
    CHECK(insert_entry(&table, kTargetBEa, 4, target_b_abi));
    (void)target_transfer;
    GuestAbi caller_abi;
    Diagnostic diagnostic;
    const bool inserted =
        insert_analyzed_root(code, kCallerEa, &table, &caller_abi, &diagnostic);
    CHECK(inserted);
    if (!inserted) {
        print_diagnostic(label, diagnostic);
        return;
    }
    const FunctionEntry* caller = table.find_by_ea(kCallerEa);
    CHECK(caller != nullptr);
    if (caller == nullptr) {
        return;
    }
    LeafCodegenResult out = sentinel_result();
    Diagnostic gen_diagnostic;
    const bool generated =
        age::engine::codegen::unified_test::generate_unified_function(
            *caller, bytes_span(code), table, &out, &gen_diagnostic);
    CHECK(!generated);
    CHECK(is_sentinel(out));
    CHECK(gen_diagnostic.code == "gen.undef_value_use");
    CHECK(gen_diagnostic.form.has_value() &&
          gen_diagnostic.form.value() == "call_arg_gpr_undefined");
    CHECK(gen_diagnostic.fn_ea == kCallerEa);
    if (generated || gen_diagnostic.code != "gen.undef_value_use" ||
        !gen_diagnostic.form.has_value() ||
        gen_diagnostic.form.value() != "call_arg_gpr_undefined") {
        print_diagnostic(label, gen_diagnostic);
    }
}

void test_call_arg_validation() {
    const GuestAbi no_arg_abi =
        make_stack_abi(0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
    const GuestAbi this_abi =
        make_this_stack_abi(0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0,
                            true);

    // call-before-this: ECX was never defined and the caller ABI does not
    // declare an ECX register parameter -> fail at the call.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.call(kTargetBEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        check_call_arg_failure(a.code, no_arg_abi, this_abi, 0,
                               "call before defining this/ECX", false);
    }
    // Defining ECX before the call passes.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.mov_ecx_imm(0x1234u);
        a.call(kTargetBEa);
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetBEa, 4, this_abi));
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        CHECK(insert_analyzed_root(a.code, kCallerEa, &table, &caller_abi,
                                   &diagnostic));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller != nullptr) {
            LeafCodegenResult result;
            Diagnostic gen_diagnostic;
            CHECK(age::engine::codegen::unified_test::generate_unified_function(
                *caller, bytes_span(a.code), table, &result,
                &gen_diagnostic));
        }
    }
    // A prior call clobbers ECX; an explicit xor ecx,ecx clears the clobber
    // and redefines it, so the later this call passes.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.mov_ecx_imm(0x1234u);
        a.call(kTargetAEa);          // clobbers ECX/EDX
        a.emit({0x31, 0xC9});        // xor ecx,ecx (clear + redefine)
        a.call(kTargetBEa);          // this target
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, no_arg_abi));
        CHECK(insert_entry(&table, kTargetBEa, 4, this_abi));
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        CHECK(insert_analyzed_root(a.code, kCallerEa, &table, &caller_abi,
                                   &diagnostic));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller != nullptr) {
            FunctionAnalysis analysis;
            CHECK(analyze_bytes(a.code, kCallerEa, &analysis, &diagnostic));
            // At the second call (after xor) the clobbered mask is cleared.
            for (const auto& fact : analysis.facts.insn_definedness) {
                if (fact.ea == kCallerEa + 15u) {
                    CHECK(fact.gpr_clobbered_before[1] == 0);
                    CHECK(fact.gpr_defined_before[1] == 0x0F);
                }
            }
            LeafCodegenResult result;
            Diagnostic gen_diagnostic;
            CHECK(age::engine::codegen::unified_test::generate_unified_function(
                *caller, bytes_span(a.code), table, &result,
                &gen_diagnostic));
        }
    }
    // Prior call clobbers ECX and the following this call does not redefine
    // it -> generation validation fails even though State.defined stays 0x0F.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.mov_ecx_imm(0x1234u);
        a.call(kTargetAEa);          // clobbers ECX/EDX
        a.call(kTargetBEa);          // stale ECX as this argument
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        // Check the call-point facts as well: defined stays 0x0F, clobbered
        // ECX/EDX become 0x0F (F2a leaves State.defined unchanged).
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(a.code, kCallerEa, &analysis, &diagnostic));
        bool saw_second_call = false;
        for (const auto& fact : analysis.facts.insn_definedness) {
            if (fact.ea == kCallerEa + 13u) {
                saw_second_call = true;
                CHECK(fact.gpr_defined_before[1] == 0x0F);
                CHECK(fact.gpr_clobbered_before[1] == 0x0F);
                CHECK(fact.gpr_clobbered_before[2] == 0x0F);
                CHECK(fact.gpr_clobbered_before[0] == 0x00);
            }
        }
        CHECK(saw_second_call);
        check_call_arg_failure(a.code, no_arg_abi, this_abi, 0,
                               "stale ECX after prior call", true);
    }
    // Entry ABI declares ECX (this) and the call uses it without a prior call:
    // the entry live-in exempts the missing definition -> passes.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0x89, 0xC8});        // mov eax,ecx (entry live-in ECX)
        a.call(kTargetBEa);          // this high-level pass-through
        a.emit({0x5D});
        a.emit({0xC3});
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetBEa, 4, this_abi));
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        CHECK(insert_analyzed_root(a.code, kCallerEa, &table, &caller_abi,
                                   &diagnostic));
        CHECK(caller_abi.this_loc.kind == Location::Kind::Reg);
        CHECK(caller_abi.this_loc.reg == Reg::ECX);
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller != nullptr) {
            LeafCodegenResult result;
            Diagnostic gen_diagnostic;
            CHECK(age::engine::codegen::unified_test::generate_unified_function(
                *caller, bytes_span(a.code), table, &result,
                &gen_diagnostic));
            CHECK(result.declaration ==
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 this_ptr);");
        }
    }
    // Entry ABI declares ECX (this) but an earlier call clobbers it before
    // the this call: the ABI parameter cannot clear the clobber -> fails.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.emit({0x89, 0xC8});        // mov eax,ecx (entry live-in ECX)
        a.call(kTargetAEa);          // clobber ECX/EDX
        a.call(kTargetBEa);          // stale ECX as this argument
        a.emit({0x5D});
        a.emit({0xC3});
        check_call_arg_failure(a.code, no_arg_abi, this_abi, 0,
                               "entry ABI param cannot clear clobber", true);
    }
    // Different blocks join: one path calls (clobbers ECX), the other does
    // not; meet_state ORs clobbered bytes -> the joined this call fails.
    {
        Asm a(kCallerEa);
        a.emit({0x55});
        a.emit({0x8B, 0xEC});
        a.mov_ecx_imm(0x1234u);
        a.emit({0x31, 0xC0});        // xor eax,eax (defines tracked flags)
        const guest_ea jz_at = a.ea();
        a.emit({0x74, 0x00});        // jz join (patched below)
        a.call(kTargetAEa);          // fallthrough path clobbers ECX
        const guest_ea jmp_at = a.ea();
        a.emit({0xEB, 0x00});        // jmp join (patched below)
        const guest_ea join_at = a.ea();
        a.call(kTargetBEa);          // joined call: ECX this
        a.mov_eax_imm(1u);
        a.emit({0x5D});
        a.emit({0xC3});
        a.code[static_cast<std::size_t>(jz_at - kCallerEa + 1)] =
            static_cast<u8>(join_at - (jz_at + 2));
        a.code[static_cast<std::size_t>(jmp_at - kCallerEa + 1)] =
            static_cast<u8>(join_at - (jmp_at + 2));
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetAEa, 4, no_arg_abi));
        CHECK(insert_entry(&table, kTargetBEa, 4, this_abi));
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        CHECK(insert_analyzed_root(a.code, kCallerEa, &table, &caller_abi,
                                   &diagnostic));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller != nullptr) {
            LeafCodegenResult out = sentinel_result();
            Diagnostic gen_diagnostic;
            const bool generated =
                age::engine::codegen::unified_test::generate_unified_function(
                    *caller, bytes_span(a.code), table, &out,
                    &gen_diagnostic);
            CHECK(!generated);
            CHECK(is_sentinel(out));
            CHECK(gen_diagnostic.code == "gen.undef_value_use");
            CHECK(gen_diagnostic.form.has_value() &&
                  gen_diagnostic.form.value() == "call_arg_gpr_undefined");
            CHECK(gen_diagnostic.insn_ea.has_value() &&
                  gen_diagnostic.insn_ea.value() == join_at);
        }
    }
}

// ---------------------------------------------------------------------------
// Target/caller shape negatives and caller-saved target-write handling.
// ---------------------------------------------------------------------------
void test_target_shape_and_writes_negatives() {
    // Caller that calls target with no pushes; caller itself is valid.
    Asm a(kCallerEa);
    a.emit({0x55});
    a.emit({0x8B, 0xEC});
    a.mov_ecx_imm(0x1234u);
    a.call(kTargetBEa);
    a.mov_eax_imm(1u);
    a.emit({0x5D});
    a.emit({0xC3});
    const Bytes caller_code = a.code;

    auto expect_target_failure = [&](const GuestAbi& target_abi,
                                     const char* expected_code,
                                     const char* expected_form,
                                     const char* label) {
        FunctionTable table;
        CHECK(insert_entry(&table, kTargetBEa, 4, target_abi));
        GuestAbi caller_abi;
        Diagnostic diagnostic;
        CHECK(insert_analyzed_root(caller_code, kCallerEa, &table,
                                   &caller_abi, &diagnostic));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return;
        }
        LeafCodegenResult out = sentinel_result();
        Diagnostic gen_diagnostic;
        const bool generated =
            age::engine::codegen::unified_test::generate_unified_function(
                *caller, bytes_span(caller_code), table, &out,
                &gen_diagnostic);
        CHECK(!generated);
        CHECK(is_sentinel(out));
        CHECK(gen_diagnostic.code == expected_code);
        CHECK(gen_diagnostic.form.has_value() &&
              gen_diagnostic.form.value() == expected_form);
        if (generated || gen_diagnostic.code != expected_code ||
            !gen_diagnostic.form.has_value() ||
            gen_diagnostic.form.value() != expected_form) {
            print_diagnostic(label, gen_diagnostic);
        }
    };

    // Non-this Reg ECX + Stack target remains rejected.
    {
        GuestAbi abi = base_abi();
        abi.params.push_back(make_reg_param(0, Reg::ECX, false));
        abi.params.push_back(make_stack_param(1, 0));
        abi.params_count = 2;
        expect_target_failure(abi, "gen.abi_missing",
                              "function_call_target_abi",
                              "non-this Reg+Stack target");
    }
    // Stack parameter with is_this=true remains rejected.
    {
        GuestAbi abi = make_stack_abi(1, RegSet::of(Reg::EAX),
                                      CleanupOwner::Caller, 0);
        abi.params[0].is_this = true;
        expect_target_failure(abi, "gen.abi_missing",
                              "function_call_target_abi",
                              "Stack-is_this target");
    }
    // A this parameter at index 1 remains rejected.
    {
        GuestAbi abi = base_abi();
        abi.params.push_back(make_stack_param(0, 0));
        abi.params.push_back(make_reg_param(1, Reg::ECX, true));
        abi.params_count = 2;
        abi.this_unused = false;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        expect_target_failure(abi, "gen.abi_missing",
                              "function_call_target_abi",
                              "this at target index 1");
    }
    // A this / Reg parameter in a non-ECX register remains rejected.
    {
        GuestAbi abi = base_abi();
        abi.params.push_back(make_reg_param(0, Reg::EDX, true));
        abi.params_count = 1;
        abi.this_unused = false;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        expect_target_failure(abi, "gen.abi_missing",
                              "function_call_target_abi",
                              "this in non-ECX Reg");
    }
    // Target writes {EAX,ECX} are legal for the this+stack shape: the caller
    // treats ECX as clobbered after the call. Only out-of-contract writes
    // (e.g. callee-saved) fail the target-writes contract; the EAX return is
    // carried by ret.regs.
}

void test_caller_shape_negatives() {
    // A simple valid analyzed function; check_caller_abi fails before the
    // entry/analysis identity checks, so the caller ABI shape is isolated.
    const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00,
                        0x00, 0x5D, 0xC3};
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(code, kCallerEa, &analysis, &diagnostic));

    auto expect_caller_failure = [&](const GuestAbi& abi, const char* label) {
        FunctionTable table;
        CHECK(insert_entry(&table, kCallerEa, code.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        LeafCodegenResult out = sentinel_result();
        Diagnostic gen_diagnostic;
        GenerateInputs inputs;
        const bool generated = age::engine::codegen::generate_function(
            *entry, analysis, inputs, &out, &gen_diagnostic);
        CHECK(!generated);
        CHECK(is_sentinel(out));
        CHECK(gen_diagnostic.code == "gen.abi_missing");
        CHECK(gen_diagnostic.form.has_value() &&
              gen_diagnostic.form.value() == "function_abi");
        if (generated || gen_diagnostic.code != "gen.abi_missing" ||
            !gen_diagnostic.form.has_value() ||
            gen_diagnostic.form.value() != "function_abi") {
            print_diagnostic(label, gen_diagnostic);
        }
    };

    // Mixed Stack + non-this Reg caller parameters remain rejected.
    {
        GuestAbi abi = base_abi();
        abi.params.push_back(make_reg_param(0, Reg::ECX, false));
        abi.params.push_back(make_stack_param(1, 0));
        abi.params_count = 2;
        expect_caller_failure(abi, "mixed Stack+Reg caller");
    }
    // A Stack parameter with is_this=true remains rejected.
    {
        GuestAbi abi = make_stack_abi(1, RegSet::of(Reg::EAX),
                                      CleanupOwner::Caller, 0);
        abi.params[0].is_this = true;
        expect_caller_failure(abi, "Stack-is_this caller");
    }
    // this + another non-this Reg parameter remains rejected.
    {
        GuestAbi abi = base_abi();
        abi.params.push_back(make_reg_param(0, Reg::ECX, true));
        abi.params.push_back(make_reg_param(1, Reg::EDX, false));
        abi.params_count = 2;
        abi.this_unused = false;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        expect_caller_failure(abi, "this+Reg caller");
    }
    // A this parameter outside index 0 remains rejected.
    {
        GuestAbi abi = base_abi();
        abi.params.push_back(make_stack_param(0, 0));
        abi.params.push_back(make_reg_param(1, Reg::ECX, true));
        abi.params_count = 2;
        abi.this_unused = false;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        expect_caller_failure(abi, "this at caller index 1");
    }
    // Explicit fixed RegisterParameter (pure Reg ECX, non-this) remains a
    // supported caller shape and generates (base, a0). The facts need an ECX
    // live-in (as the fixed policy requires); auto would have selected This.
    {
        FunctionAnalysis leaf_analysis;
        CHECK(analyze_bytes(k48e630Shape, kLeafEa, &leaf_analysis,
                            &diagnostic));
        const AbiFacts facts =
            age::engine::codegen::abi_facts_from_analysis(leaf_analysis);
        GuestAbi fixed;
        Diagnostic fixed_diagnostic;
        CHECK(age::engine::abi::infer_generic_abi_from_facts(
            facts, kLeafEa, EcxRolePolicy::Fixed, EcxRole::RegisterParameter,
            &fixed, &fixed_diagnostic));
        FunctionTable table;
        CHECK(insert_entry(&table, kLeafEa, k48e630Shape.size(), fixed));
        const FunctionEntry* entry = table.find_by_ea(kLeafEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic gen_diagnostic;
            CHECK(age::engine::codegen::unified_test::generate_unified_function(
                *entry, bytes_span(k48e630Shape), table, &result,
                &gen_diagnostic));
            CHECK(result.declaration ==
                  "u32 lift_fn_1_70004000(std::uint8_t* base, u32 a0);");
        }
    }
}

// ---------------------------------------------------------------------------
// Optional real-AGE branch (identity locators only; no aggregate pins).
// ---------------------------------------------------------------------------
bool read_image_bytes(const loader::PeImage& image, guest_ea begin,
                      guest_ea end, Bytes* out) {
    out->clear();
    out->reserve(static_cast<std::size_t>(end - begin));
    for (guest_ea ea = begin; ea < end; ++ea) {
        if (ea < image.image_base) {
            return false;
        }
        const u32 rva = ea - image.image_base;
        const loader::PeSection* section = image.section_of_rva(rva);
        if (section == nullptr) {
            return false;
        }
        const age::engine::u64 delta = static_cast<age::engine::u64>(rva) -
                                       section->va;
        if (delta >= section->raw_size || delta >= section->vsize) {
            return false;
        }
        const age::engine::u64 offset =
            static_cast<age::engine::u64>(section->raw_offset) + delta;
        if (offset >= image.bytes.size()) {
            return false;
        }
        out->push_back(image.bytes[static_cast<std::size_t>(offset)]);
    }
    return true;
}

bool recover_real(const loader::PeImage& image, guest_ea ea,
                  const std::vector<guest_ea>& all_others,
                  FunctionExtent* extent, std::string* error) {
    std::vector<guest_ea> others;
    for (guest_ea candidate : all_others) {
        if (candidate != ea) {
            others.push_back(candidate);
        }
    }
    FunctionExtentInputs inputs;
    inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    return age::engine::codegen::recover_function_extent(image, kModuleId, ea,
                                                         inputs, extent,
                                                         error);
}

bool copy_hull(const loader::PeImage& image, const FunctionExtent& extent,
               Bytes* hull) {
    if (extent.normal_ranges.empty()) {
        return false;
    }
    const guest_ea begin = extent.normal_ranges.front().begin;
    const guest_ea end = extent.normal_ranges.back().end;
    if (end <= begin) {
        return false;
    }
    hull->assign(static_cast<std::size_t>(end - begin), 0);
    for (const CodeRange& range : extent.normal_ranges) {
        Bytes bytes;
        if (!read_image_bytes(image, range.begin, range.end, &bytes) ||
            bytes.size() != static_cast<std::size_t>(range.end - range.begin)) {
            return false;
        }
        std::copy(bytes.begin(), bytes.end(),
                  hull->begin() + static_cast<std::ptrdiff_t>(range.begin -
                                                              begin));
    }
    return true;
}

void test_real_asset(const std::string& asset) {
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[frameless-this-real] asset=%s loaded=%s error='%s'\n",
                asset.c_str(), loaded ? "yes" : "no", error.c_str());
    CHECK(loaded);
    if (!loaded) {
        return;
    }
    constexpr guest_ea k48e600 = 0x0048E600u;  // identity locators only
    constexpr guest_ea k48e620 = 0x0048E620u;
    constexpr guest_ea k48e630 = 0x0048E630u;
    constexpr guest_ea k48e640 = 0x0048E640u;
    constexpr guest_ea k48e730 = 0x0048E730u;
    constexpr guest_ea k48e8d0 = 0x0048E8D0u;
    const guest_ea entry_ea = image.image_base + image.entry_rva;
    const std::vector<guest_ea> all_others = {
        entry_ea, k48e600, k48e620, k48e630, k48e640, k48e730, k48e8d0};

    auto analyze_real = [&](guest_ea ea, FunctionExtent* extent,
                            FunctionAnalysis* analysis, bool require_complete,
                            const char* label) {
        std::string extent_error;
        const bool extent_ok =
            recover_real(image, ea, all_others, extent, &extent_error);
        std::printf(
            "[frameless-this-real] %s extent complete=%d ranges=%zu "
            "error='%s'\n",
            label, extent->complete ? 1 : 0, extent->normal_ranges.size(),
            extent_error.c_str());
        CHECK(extent_ok);
        if (!extent_ok) {
            return false;
        }
        CHECK(!extent->normal_ranges.empty());
        if (require_complete) {
            CHECK(extent->complete);
        }
        Bytes hull;
        CHECK(copy_hull(image, *extent, &hull));
        if (hull.empty()) {
            return false;
        }
        FunctionAnalysisOptions options;
        options.normal_ranges = std::span<const CodeRange>(
            extent->normal_ranges.data(), extent->normal_ranges.size());
        Diagnostic diagnostic;
        const bool analyzed = age::engine::codegen::analyze_function(
            std::span<const u8>(hull.data(), hull.size()), ea, options,
            analysis, &diagnostic);
        CHECK(analyzed);
        if (!analyzed) {
            print_diagnostic(label, diagnostic);
            return false;
        }
        return true;
    };

    auto check_frameless_real = [&](guest_ea ea, bool five_stores,
                                    const char* label) {
        FunctionExtent extent;
        FunctionAnalysis analysis;
        if (!analyze_real(ea, &extent, &analysis, true, label)) {
            return;
        }
        const auto& facts = analysis.facts;
        CHECK(facts.stack_base_model == StackBaseModel::NoStackAccess);
        CHECK(!facts.frame_unknown);
        CHECK(facts.entry_live_in == RegSet::of(Reg::ECX));
        CHECK(facts.exit_writes.contains(Reg::EAX));
        CHECK(facts.stack_arg_reads.empty());
        CHECK(facts.saved_restored.empty());
        CHECK(facts.local_slots.empty());
        CHECK(facts.prologue_setup_writes.mask() == 0);
        CHECK(facts.normal_returns.size() == 1);
        CHECK(facts.call_sites.empty());
        if (five_stores) {
            CHECK(facts.memory_writes.size() == 5);
            CHECK(facts.memory_reads.empty());
            CHECK(facts.exit_writes ==
                  (RegSet::of(Reg::EAX).with(Reg::ECX)));
        } else {
            CHECK(facts.memory_reads.size() == 1);
            CHECK(facts.memory_writes.empty());
        }
        EcxRole role = EcxRole::NotAParameter;
        Diagnostic role_diagnostic;
        const AbiFacts projected =
            age::engine::codegen::abi_facts_from_analysis(analysis);
        CHECK(age::engine::abi::select_ecx_role_from_facts(
            projected, ea, &role, &role_diagnostic));
        CHECK(role == EcxRole::ThisParameter);
        GuestAbi abi;
        Diagnostic abi_diagnostic;
        CHECK(infer_auto(projected, ea, &abi, &abi_diagnostic));
        CHECK(abi.params_count == 1);
        CHECK(abi.params.size() == 1);
        if (abi.params.size() == 1) {
            CHECK(abi.params[0].loc.kind == Location::Kind::Reg);
            CHECK(abi.params[0].loc.reg == Reg::ECX);
            CHECK(abi.params[0].is_this);
        }
        CHECK(abi.this_loc.kind == Location::Kind::Reg);
        CHECK(abi.this_loc.reg == Reg::ECX);
        CHECK(!abi.this_unused);
        CHECK(abi.cleanup.owner == CleanupOwner::Caller);
        CHECK(abi.cleanup.ret_imm_bytes == 0);
        CHECK(abi.cleanup.unique_ret);
        CHECK(abi.cleanup.normal_ret_count == 1);
        CHECK(abi.writes == facts.exit_writes);

        FunctionTable table;
        CHECK(insert_entry_ranges(&table, ea, abi, extent.normal_ranges));
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        Bytes hull;
        CHECK(copy_hull(image, extent, &hull));
        LeafCodegenResult result;
        Diagnostic gen_diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *entry, std::span<const u8>(hull.data(), hull.size()), table,
            &result, &gen_diagnostic));
        CHECK(!result.symbol.empty());
        CHECK(!result.declaration.empty());
        CHECK(!result.definition.empty());
        CHECK(result.definition.find("r_ecx = this_ptr;") !=
              std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);
    };

    check_frameless_real(k48e600, true, "0x48E600");
    check_frameless_real(k48e630, false, "0x48E630");

    // 0x48E730: analysis succeeds but the body-push live-in is
    // {ECX,ESI,EDI}; facts-auto fails facts_ecx_role and the explicit This
    // policy fails facts_entry_live_in. It is NOT an ABI/generate success in
    // F2a.
    {
        FunctionExtent extent;
        FunctionAnalysis analysis;
        if (analyze_real(k48e730, &extent, &analysis, true, "0x48E730")) {
            const auto& facts = analysis.facts;
            CHECK(facts.entry_live_in ==
                  (RegSet::of(Reg::ECX).with(Reg::ESI).with(Reg::EDI)));
            const AbiFacts projected =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            EcxRole role = EcxRole::NotAParameter;
            Diagnostic role_diagnostic;
            CHECK(!age::engine::abi::select_ecx_role_from_facts(
                projected, k48e730, &role, &role_diagnostic));
            CHECK(role == EcxRole::NotAParameter);
            CHECK(role_diagnostic.code == "gen.abi_missing");
            CHECK(role_diagnostic.form.has_value() &&
                  role_diagnostic.form.value() == "facts_ecx_role");
            GuestAbi auto_abi = base_abi();
            Diagnostic auto_diagnostic;
            CHECK(!infer_auto(projected, k48e730, &auto_abi, &auto_diagnostic));
            CHECK(auto_diagnostic.form.has_value() &&
                  auto_diagnostic.form.value() == "facts_ecx_role");
            GuestAbi this_abi = base_abi();
            Diagnostic this_diagnostic;
            CHECK(!age::engine::abi::infer_generic_abi_from_facts(
                projected, k48e730, EcxRolePolicy::Fixed,
                EcxRole::ThisParameter, &this_abi, &this_diagnostic));
            CHECK(this_diagnostic.form.has_value() &&
                  this_diagnostic.form.value() == "facts_entry_live_in");
            std::printf(
                "[frameless-this-real] 0x48E730 entry_live_in=0x%08X "
                "auto_form=%s (abi_failed, not generated)\n",
                facts.entry_live_in.mask(),
                auto_diagnostic.form->c_str());
        }
    }
}

void test_synthetic() {
    test_frameless_leaf_and_abi();
    test_ebp_this_stack_root();
    test_caller_target_this_stack();
    test_call_args_across_ecx_setup();
    test_call_args_across_ecx_memory_setup();
    test_call_args_across_value_computation();
    test_frameless_caller_call_plan();
    test_early_push_pending_resolution();
    test_pure_reg_ecx_target();
    test_call_arg_validation();
    test_target_shape_and_writes_negatives();
    test_caller_shape_negatives();
}

}  // namespace

int main(int argc, char** argv) {
    test_synthetic();
    if (argc > 1) {
        test_real_asset(argv[1]);
    }
    std::printf("[frameless-this] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
