// Module 12 synthetic 03-S2a-2 direct-call probe-only generator.
//
// SYNTHETIC fixture; not AGE.EXE; unrelated to any real AGE function; no real
// AGE bytes/pin/function discovery. It exercises the S2a-2 T0 direct guest
// call path end to end with hand-built 02 FunctionEntry/GuestAbi records:
//   03 analyze_function (unified facts) -> 03 call_plan_resolver (02
//   FunctionTable exact lookup / target ABI) -> 03 generate_function
//   (shared generation validation + CfgEmitter typed host call).
// Writes only direct_call_leaf.{h,cpp} under the supplied output directory.
//
// Caller EA 0x70001000 (21 bytes): standard EBP frame, a0/a1 stack params,
//   adjacent argument pushes, call 0x70002000, immediate add esp,8 cleanup,
//   plain ret.
// Callee EA 0x70002000 (11 bytes): standard EBP frame, a0 - a1, plain ret.
// Both GuestAbi records are constructed by hand (02 ABI inference does not
// cover call shapes yet):
//   callee: 2x I32 Stack, return I32/{EAX}, cleanup Caller/0, writes {EAX};
//   caller: same params/return/cleanup, writes {EAX, ECX}.
// Both share one structural AbiKey and therefore one AbiId; their per-entry
// writes differ, and the generator must read the per-entry ABI.
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/abi_facts.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/emit_util.h"
#include "codegen/function_codegen.h"
#include "codegen/generation_validation.h"
#include "codegen/leaf_codegen.h"
#include "codegen/out_model.h"
#include "codegen/validator.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u16;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallResolutionConstraints;
using age::engine::codegen::CallResolutionError;
using age::engine::codegen::CallResolutionInputs;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::out::CommentLine;

constexpr guest_ea kCallerEa = 0x70001000u;
constexpr guest_ea kCalleeEa = 0x70002000u;
constexpr std::array<u8, 21> kCallerBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x51, 0x50,
    0xE8, 0xF0, 0x0F, 0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
constexpr std::array<u8, 11> kCalleeBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B, 0x45, 0x0C, 0x5D, 0xC3};

GuestAbi make_abi(std::size_t params, RegSet writes) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = static_cast<u16>(params);
    for (std::size_t i = 0; i < params; ++i) {
        GuestParam p;
        p.index = static_cast<u16>(i);
        p.cls = AbiClass::I32;
        p.size = 4;
        p.is_this = false;
        p.loc.kind = Location::Kind::Stack;
        p.loc.reg = Reg::NONE;
        p.loc.reg_hi = Reg::NONE;
        p.loc.reg_width = 32;
        p.loc.stack_off = static_cast<u16>(i * 4);
        p.loc.size = 4;
        abi.params.push_back(p);
    }
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

bool insert_entry(FunctionTable& table, guest_ea ea, std::size_t length,
                  const GuestAbi& abi) {
    ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = 0;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), 1,
                          RangeRole::NormalBody};
    return table.insert(root, abi, range, nullptr);
}

bool write_if_changed(const fs::path& path, const std::string& content,
                      std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (in) {
        const std::string existing(
            (std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>());
        if (existing == content) {
            return true;
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        *error = "cannot open output file for writing: " + path.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) {
        *error = "failed writing output file: " + path.string();
        return false;
    }
    return true;
}

RegSet caller_register_parameter_regs(const GuestAbi& abi) {
    RegSet allowed;
    auto add = [&allowed](Reg reg) {
        if (reg == Reg::NONE || reg == Reg::EBP || reg == Reg::ESP) {
            return;
        }
        allowed.add(reg);
    };
    for (const GuestParam& param : abi.params) {
        if (param.loc.kind == Location::Kind::Reg) {
            add(param.loc.reg);
        } else if (param.loc.kind == Location::Kind::RegPair) {
            add(param.loc.reg);
            add(param.loc.reg_hi);
        }
    }
    return allowed;
}

// R3 S2 T0 probe path: analyze -> resolver (T0 constraints) ->
// generate_function (T0 validation inputs and old T0 header comment). This
// mirrors the legacy adapter's public behavior without calling the adapter.
bool generate_t0_entry(const FunctionEntry& entry, std::span<const u8> code,
                       const FunctionTable& table, LeafCodegenResult* result,
                       Diagnostic* diagnostic) {
    FunctionAnalysis analysis;
    if (!age::engine::codegen::analyze_function(
            code, entry.ea,
            std::span<const CodeRange>(entry.ranges.data(),
                                       entry.ranges.size()),
            &analysis, diagnostic)) {
        return false;
    }
    CallResolutionConstraints constraints;
    constraints.require_target_writes_eax = true;
    constraints.require_t0_arg_gprs = true;
    constraints.require_t0_abi_shape = true;
    CallResolutionInputs resolution_inputs{entry, analysis, table};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    if (!age::engine::codegen::resolve_call_plans(
            resolution_inputs, constraints, &plans, &resolution_error)) {
        std::fprintf(stderr,
                     "direct_call probe generator: call plan resolution "
                     "failed: %s\n",
                     resolution_error.reason.c_str());
        return false;
    }
    GenerationValidationInputs validation;
    validation.abi = &entry.abi;
    validation.whole.entry_live_in = RegSet{};
    validation.whole.require_exit_writes_equal_abi = true;
    validation.whole.require_exit_writes_contain_eax = true;
    validation.whole.require_stack_arg_reads_map_to_abi_params = true;
    validation.require_return_defs_contain_eax = true;
    RegSet legacy_exit_writes = analysis.facts.exit_writes;
    for (const CallSiteFact& site : analysis.facts.call_sites) {
        if (site.kind == CallTargetKind::Direct) {
            legacy_exit_writes.add(Reg::EAX);
            break;
        }
    }
    validation.exit_writes_view = &legacy_exit_writes;
    validation.enforce_gpr_definedness = true;
    validation.allowed_entry_live_in =
        caller_register_parameter_regs(entry.abi);

    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plans.data(), plans.size());
    inputs.header_comments = {
        CommentLine{"guest fn " +
                    age::engine::codegen::detail::format_ea(entry.ea) +
                    " (03-S2a-2 T0 direct guest call; host params from stack "
                    "args; no guest stack state)"},
    };
    inputs.validation = validation;
    return age::engine::codegen::generate_function(entry, analysis, inputs,
                                                   result, diagnostic);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr,
                     "usage: age_engine_03_direct_call_probe_gen "
                     "<output-dir>\n");
        return 2;
    }
    const fs::path output_dir(argv[1]);

    FunctionTable table;
    const GuestAbi callee_abi = make_abi(2, RegSet::of(Reg::EAX));
    const GuestAbi caller_abi = make_abi(
        2, RegSet::of(Reg::EAX).with(Reg::ECX));
    // Insert the callee first so the shape cache sees writes {EAX}; the
    // caller entry has the same AbiId but per-entry writes {EAX, ECX}.
    if (!insert_entry(table, kCalleeEa, kCalleeBody.size(), callee_abi) ||
        !insert_entry(table, kCallerEa, kCallerBody.size(), caller_abi)) {
        std::fprintf(stderr,
                     "direct_call probe generator: FunctionTable insert "
                     "failed\n");
        return 1;
    }
    const FunctionEntry* callee_entry = table.find_by_ea(kCalleeEa);
    const FunctionEntry* caller_entry = table.find_by_ea(kCallerEa);
    if (callee_entry == nullptr || caller_entry == nullptr) {
        std::fprintf(stderr,
                     "direct_call probe generator: find_by_ea missed\n");
        return 1;
    }
    if (callee_entry->abi_id == 0 ||
        callee_entry->abi_id != caller_entry->abi_id) {
        std::fprintf(stderr,
                     "direct_call probe generator: fixture entries do not "
                     "share one AbiId as expected\n");
        return 1;
    }

    Diagnostic diagnostic;
    LeafCodegenResult callee_result;
    if (!generate_t0_entry(
            *callee_entry,
            std::span<const u8>(kCalleeBody.data(), kCalleeBody.size()), table,
            &callee_result, &diagnostic)) {
        std::fprintf(stderr,
                     "direct_call probe generator: callee codegen failed: "
                     "%s/%s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        return 1;
    }
    LeafCodegenResult caller_result;
    if (!generate_t0_entry(
            *caller_entry,
            std::span<const u8>(kCallerBody.data(), kCallerBody.size()), table,
            &caller_result, &diagnostic)) {
        std::fprintf(stderr,
                     "direct_call probe generator: caller codegen failed: "
                     "%s/%s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        return 1;
    }

    std::string header;
    header += "// Generated by age_engine_03_direct_call_probe_gen; do not "
              "edit.\n";
    header += "// SYNTHETIC 03-S2a-2 direct-call fixture; not AGE.EXE; "
              "unrelated to any real AGE function; no real AGE bytes/pin/"
              "function discovery.\n";
    header += "// Caller EA 0x70001000 (21 bytes) / callee EA 0x70002000 (11 "
              "bytes); module id 1. Both hand-built GuestAbi records share "
              "one AbiId (same structural key) but keep per-entry writes "
              "(callee {EAX}; caller {EAX, ECX}); the generator reads the "
              "per-entry ABI.\n";
    header += "// The caller host signature is u32 lift_fn_1_70001000("
              "std::uint8_t* base, u32 a0, u32 a1); the callee signature is "
              "u32 lift_fn_1_70002000(std::uint8_t* base, u32 a0, u32 a1).\n";
    header += "\n#pragma once\n\n#include \"age/contracts/types.h\"\n\n";
    header += "namespace age::engine::generated {\n\n";
    header += callee_result.declaration;
    header += "\n";
    header += caller_result.declaration;
    header += "\n\n}  // namespace age::engine::generated\n";

    std::string source;
    source += "// Generated by age_engine_03_direct_call_probe_gen; do not "
              "edit.\n";
    source += "// SYNTHETIC 03-S2a-2 direct-call fixture; not AGE.EXE; "
              "unrelated to any real AGE function; no real AGE bytes/pin/"
              "function discovery.\n";
    source += "\n#include \"direct_call_leaf.h\"\n\n";
    source += "namespace age::engine::generated {\n\n";
    source += callee_result.definition;
    source += "\n\n";
    source += caller_result.definition;
    source += "\n\n}  // namespace age::engine::generated\n";

    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        std::fprintf(stderr,
                     "direct_call probe generator: cannot create '%s': %s\n",
                     output_dir.string().c_str(), ec.message().c_str());
        return 2;
    }
    std::string error;
    if (!write_if_changed(output_dir / "direct_call_leaf.h", header, &error) ||
        !write_if_changed(output_dir / "direct_call_leaf.cpp", source,
                          &error)) {
        std::fprintf(stderr, "direct_call probe generator: %s\n",
                     error.c_str());
        return 2;
    }
    std::printf(
        "direct_call probe generator: generated direct_call_leaf.h/"
        "direct_call_leaf.cpp (SYNTHETIC; not AGE.EXE; shared AbiId=%u; "
        "caller=%s; callee=%s)\n",
        static_cast<unsigned>(caller_entry->abi_id),
        caller_result.symbol.c_str(), callee_result.symbol.c_str());
    return 0;
}
