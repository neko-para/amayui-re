// Module 12 synthetic V3 CFG SAR-ZF probe-only generator.
//
// SYNTHETIC probe fixture; not AGE.EXE; unrelated to any real AGE function;
// no real AGE bytes/pin/function discovery. This small fixture exists to
// exercise SAR's ZF definition end-to-end through the V3 closed path:
//   cmp eax,ecx; sar eax,31; jz zero; mov eax,1; ...; ret
// For x in [0, 0x7FFFFFFF] the SAR result is 0 (ZF=1) and the function
// returns 0; for x >= 0x80000000 the SAR result is 0xFFFFFFFF (ZF=0) and it
// returns 1. The preceding cmp is deliberate: if SAR did not overwrite ZF,
// x=5 with ecx=6 (cmp ZF=0) or x=0x80000000 with ecx=0x80000000 (cmp ZF=1)
// would return the wrong value.
//
// Pipeline: 03 analyze_v3_cfg_facts -> 02 infer_v3_cfg_abi_from_facts ->
// FunctionTable -> 03 generate_v3_cfg_function. Writes only
// v3_sar_leaf.{h,cpp} under the supplied output directory.
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/abi_facts.h"
#include "codegen/leaf_codegen.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u32;
using age::engine::u8;

constexpr guest_ea kFixtureEa = 0x70002000u;
constexpr u32 kProbeModuleId = 65535u;
constexpr u32 kProbeRootOwner = 65535u;
constexpr u32 kFixtureLength = 36u;
constexpr std::array<u8, kFixtureLength> kFixtureBody = {
    0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x10,
    0x56, 0x57, 0x39, 0xC8, 0xC1, 0xF8, 0x1F, 0x74, 0x09, 0xB8, 0x01, 0x00,
    0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3, 0x31, 0xC0, 0x5F, 0x5E, 0x5D, 0xC3,
};

Diagnostic make_diagnostic(std::string code, std::string reason) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "plan";
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v3_sar_probe";
    diagnostic.reason = std::move(reason);
    return diagnostic;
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

std::string make_comment(const age::engine::abi::FunctionEntry& entry,
                         const age::engine::codegen::AbiFacts& facts) {
    std::string text;
    text += "// SYNTHETIC V3 CFG SAR-ZF fixture; not AGE.EXE; unrelated to any "
            "real AGE function; no real AGE bytes/pin/function discovery.\n";
    text += "// Fixture bytes (36): cmp eax,ecx; sar eax,31; jz zero; ...; two "
            "returns. SAR count 31 writes CF (last shifted bit) and ZF "
            "(result == 0).\n";
    text += "// Expected: x in [0, 0x7FFFFFFF] -> 0 (SAR result 0, ZF=1); x >= "
            "0x80000000 -> 1 (SAR result 0xFFFFFFFF, ZF=0). The preceding cmp "
            "is deliberately overwritten by SAR's flags.\n";
    text += "// facts: flags_read=" + std::to_string(facts.flags_read) +
            " flags_written=" + std::to_string(facts.flags_written) +
            " normal_returns=" + std::to_string(facts.normal_returns.size()) +
            " saved_restored=" + std::to_string(facts.saved_restored.size()) +
            "\n";
    text += "// V3 CFG ABI (AbiId " + std::to_string(entry.abi_id) +
            "): 3x I32 stack params, Return I32/{EAX}, Caller/0, "
            "normal_ret_count=2, this_unused, writes mask=" +
            std::to_string(entry.abi.writes.mask()) + ".\n";
    text += "// Probe-only root seed: module id/owner 65535, "
            "root_kind=OtherAddressTaken placeholder; not product function "
            "discovery/final root. Guest memory helper unchecked/not wired to "
            "07 (this fixture performs no guest memory read).\n";
    return text;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr,
                     "usage: age_engine_v3_cfg_sar_probe_generator "
                     "<output-dir>\n");
        return 2;
    }
    const fs::path output_dir(argv[1]);

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v3_cfg_facts(
            std::span<const u8>(kFixtureBody.data(), kFixtureBody.size()),
            kFixtureEa, kFixtureEa, &facts, &diagnostic)) {
        std::fprintf(stderr, "v3 SAR probe generator: facts failed: %s/%s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        return 1;
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v3_cfg_abi_from_facts(
            facts, kFixtureEa, &inferred_abi, &diagnostic)) {
        std::fprintf(stderr, "v3 SAR probe generator: inference failed: "
                             "%s/%s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        return 1;
    }

    ModuleFnDesc root{};
    root.ea = kFixtureEa;
    root.module_id = kProbeModuleId;
    root.owner = kProbeRootOwner;
    root.rva = 0x2000u;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const age::engine::abi::CodeRange range{
        kFixtureEa,
        static_cast<guest_ea>(kFixtureEa + kFixtureLength),
        kProbeModuleId,
        age::engine::abi::RangeRole::NormalBody};
    age::engine::abi::FunctionTable table;
    std::string error;
    if (!table.insert(root, inferred_abi, range, &error)) {
        std::fprintf(stderr, "v3 SAR probe generator: insert failed: %s\n",
                     error.c_str());
        return 1;
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kFixtureEa);
    if (entry == nullptr) {
        std::fprintf(stderr, "v3 SAR probe generator: find_by_ea missed\n");
        return 1;
    }
    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v3_cfg_function(
            *entry,
            std::span<const u8>(kFixtureBody.data(), kFixtureBody.size()),
            kFixtureEa, &result, &diagnostic)) {
        std::fprintf(stderr, "v3 SAR probe generator: codegen failed: %s/%s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        return 1;
    }

    std::string header;
    header += "// Generated by age_engine_v3_cfg_sar_probe_generator; do not "
              "edit.\n";
    header += make_comment(*entry, facts);
    header += "\n#pragma once\n\n#include \"age/contracts/types.h\"\n\n";
    header += "namespace age::engine::generated {\n\n";
    header += result.declaration;
    header += "\n\n}  // namespace age::engine::generated\n";

    std::string source;
    source += "// Generated by age_engine_v3_cfg_sar_probe_generator; do not "
              "edit.\n";
    source += make_comment(*entry, facts);
    source += "\n#include \"core/mem_helper.h\"\n";
    source += "#include \"v3_sar_leaf.h\"\n\n";
    source += "namespace age::engine::generated {\n\n";
    source += result.definition;
    source += "\n\n}  // namespace age::engine::generated\n";

    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        std::fprintf(stderr, "v3 SAR probe generator: cannot create '%s': %s\n",
                     output_dir.string().c_str(), ec.message().c_str());
        return 2;
    }
    if (!write_if_changed(output_dir / "v3_sar_leaf.h", header, &error) ||
        !write_if_changed(output_dir / "v3_sar_leaf.cpp", source, &error)) {
        std::fprintf(stderr, "v3 SAR probe generator: %s\n", error.c_str());
        return 2;
    }
    std::printf(
        "v3 SAR probe generator: generated v3_sar_leaf.h/v3_sar_leaf.cpp "
        "(SYNTHETIC; not AGE.EXE; EA=0x70002000; flags_read=0x%x; "
        "flags_written=0x%x; normal_returns=%zu; symbol=%s)\n",
        facts.flags_read, facts.flags_written, facts.normal_returns.size(),
        result.symbol.c_str());
    return 0;
}
