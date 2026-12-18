// Module 12 V2 real-AGE write/zeroing probe-only generation pipeline (design
// 12 §3.1/§3.4.3, §5; design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 write/zeroing straight-line leaf. It is NOT product function discovery,
// NOT a final root classification, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x4D88B0. The generator reads and
// byte-checks the actual 21-byte body [0x4D88B0, 0x4D88C5) through
// rva_to_file_offset:
//   55 8B EC 8B 4D 08 33 C0 89 01 89 41 04 89 41 08 89 41 0C 5D C3
// i.e. push ebp; mov ebp,esp; mov ecx,[ebp+8]; xor eax,eax;
//   mov [ecx],eax; mov [ecx+4],eax; mov [ecx+8],eax; mov [ecx+0Ch],eax;
//   pop ebp; ret
// Semantics: zero the four u32 values (16 bytes) at the guest address a0 and
// return EAX = 0 (I32). This is the first real guest memory write leaf.
//
// Root: probe-only seed, not Entry/Export. module id 1 / owner 1 are probe-only
// AGE main-module assignments because 01 manifest / module-id allocation is
// not implemented. root_kind=OtherAddressTaken is only a placeholder: it is
// NOT an address-taken fact, NOT a final root classification and NOT product
// function discovery. The verified direct calls at .text:0x0048CA3D and
// .text:0x0048D09A are seed/identity evidence only, not address-taken evidence.
//
// The pipeline is: 03 analyze_v2_write_facts -> 02
// infer_v2_write_abi_from_facts -> FunctionTable -> 03
// generate_v2_write_function. The generated host signature is base-first with
// a mutable base: u32 lift_fn_<module>_<ea>(std::uint8_t* base, u32 a0); the
// base is a host pointer supplied by the caller (not a guest parameter) and
// does not enter the guest value domain. Guest stores lower to the probe-only
// unchecked age::engine::mem::wr32(base, ea, value) helper
// (src/core/mem_helper.h), which loads no global base and is not wired to
// module 07's fault bridge yet. Guest registers are function-local u32s; the
// zeroing idiom xor r,r emits 0u; flags written by xor are facts only and are
// never consumed or materialized. The generator verifies the actual target
// body and direct-call bytes from the asset with rva_to_file_offset (no
// pin/manifest/asset validation is added) and writes only
// v2_write_leaf.h/v2_write_leaf.cpp under the supplied output directory
// (out/gen/v2_write). It never uses the old emulator/AOT semantics or an old
// .lst as an oracle.
//
// Usage: age_engine_v2_real_write_probe_gen <asset-path> <output-dir>
//
// Build-tool exit codes (design 12 §5.3): 0 success; 1 generation/input/
// semantic failure; 2 invocation/configuration/IO failure.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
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
#include "loader/pe_image.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

constexpr u32 kAgeImageBase = 0x400000u;
constexpr guest_ea kTargetEa = 0x004D88B0u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x15u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x01, 0x89,
    0x41, 0x04, 0x89, 0x41, 0x08, 0x89, 0x41, 0x0C, 0x5D, 0xC3,
};

// Direct-call seed evidence (not address-taken evidence). .text:0x48CA3D and
// .text:0x48D09A are `call rel32` to 0x4D88B0. Other calls exist elsewhere;
// this probe only cites the direct calls it byte-checks.
constexpr u32 kCallerCallRva0 = 0x0008CA3Du;
constexpr u32 kCallerCallRva1 = 0x0008D09Au;
constexpr u32 kCallerCallLength = 5u;
constexpr std::array<u8, kCallerCallLength> kExpectedCallerCall0 = {
    0xE8, 0x6E, 0xBE, 0x04, 0x00,
};
constexpr std::array<u8, kCallerCallLength> kExpectedCallerCall1 = {
    0xE8, 0x11, 0xB8, 0x04, 0x00,
};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_write_probe";
    diagnostic.fn_ea = fn_ea;
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

void print_diagnostic(const Diagnostic& diagnostic) {
    std::fprintf(stderr, "Diagnostic phase=%s code=%s severity=%s module=%s",
                 diagnostic.phase.c_str(), diagnostic.code.c_str(),
                 diagnostic.severity.c_str(), diagnostic.module.c_str());
    if (diagnostic.fn_ea.has_value()) {
        std::fprintf(stderr, " fn_ea=0x%08x",
                     static_cast<unsigned>(diagnostic.fn_ea.value()));
    }
    if (diagnostic.insn_ea.has_value()) {
        std::fprintf(stderr, " insn_ea=0x%08x",
                     static_cast<unsigned>(diagnostic.insn_ea.value()));
    }
    if (diagnostic.mnemonic.has_value()) {
        std::fprintf(stderr, " mnemonic=%s", diagnostic.mnemonic->c_str());
    }
    if (diagnostic.form.has_value()) {
        std::fprintf(stderr, " form=%s", diagnostic.form->c_str());
    }
    std::fprintf(stderr, "\n  reason: %s\n", diagnostic.reason.c_str());
}

int report_failure(const Diagnostic& diagnostic) {
    print_diagnostic(diagnostic);
    return 1;
}

int report_io_failure(const std::string& reason) {
    std::fprintf(stderr, "v2 real write probe generator: %s\n",
                 reason.c_str());
    return 2;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x",
                  static_cast<unsigned>(value));
    return buffer;
}

std::string hex_bytes(std::span<const u8> bytes) {
    std::string text;
    text.reserve(bytes.size() * 3);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        char buffer[4];
        std::snprintf(buffer, sizeof(buffer), "%02X", bytes[i]);
        if (i != 0) {
            text.push_back(' ');
        }
        text += buffer;
    }
    return text;
}

std::string unqualified_symbol(const std::string& symbol) {
    const std::size_t pos = symbol.rfind("::");
    return pos == std::string::npos ? symbol : symbol.substr(pos + 2);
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

// Read and verify one executable-section byte interval at an RVA. This only
// checks the bytes the probe cites as evidence; it is not asset validation.
bool verify_evidence(const age::engine::loader::PeImage& image, u32 rva,
                     std::span<const u8> expected, const char* what,
                     std::string* failure) {
    const age::engine::loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        *failure = std::string(what) + " RVA " + hex32(rva) +
                   " is not in an executable section";
        return false;
    }
    u32 offset = 0;
    if (!image.rva_to_file_offset(rva, &offset) ||
        static_cast<u64>(offset) + expected.size() > image.bytes.size()) {
        *failure = std::string(what) + " RVA " + hex32(rva) +
                   " cannot be mapped to file bytes";
        return false;
    }
    const std::span<const u8> actual(image.bytes.data() + offset,
                                     expected.size());
    if (!std::equal(actual.begin(), actual.end(), expected.begin(),
                    expected.end())) {
        *failure = std::string(what) + " bytes at RVA " + hex32(rva) +
                   " differ: expected [" + hex_bytes(expected) +
                   "] actual [" + hex_bytes(actual) + "]";
        return false;
    }
    return true;
}

std::string make_input_comment(const age::engine::loader::PeImage& image,
                               const age::engine::abi::FunctionEntry& entry,
                               const age::engine::abi::CodeRange& range,
                               u32 length) {
    std::string text;
    text += "// REAL AGE bytes: PE32 x86 asset, SHA-256 " + image.sha256 + ".\n";
    text += "// Selected EA " + hex32(entry.ea) + " (RVA " + hex32(entry.rva) +
            ", body length " + std::to_string(length) + " bytes: " +
            hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                          kExpectedBody.size())) +
            ").\n";
    text += "// Semantics: zero the four u32 values (16 bytes) at the guest "
            "address a0 and return EAX = 0 (I32). This is the first real "
            "guest memory write leaf.\n";
    text += "// Probe-only V2 write/zeroing straight-line leaf: standard EBP "
            "frame, one I32 stack-argument read at [ebp+8], base-first mutable "
            "host ABI (u32 lift_fn_...(std::uint8_t* base, u32 a0); base is a "
            "host pointer, not a guest parameter), no guest stack; guest EAX "
            "is returned directly; mov/xor r,r are 32-bit operations; guest "
            "EAX/ECX are function-local u32 values. General 32-bit guest stores "
            "lower to age::engine::mem::wr32(base, ea, value) with the 32-bit "
            "wrapping EA (base_gpr + disp) (caller-cached mutable arena base; "
            "no global base; no host pointer in the guest value domain); flags "
            "written by xor are facts only and no instruction consumes flags "
            "(not materialized and not returned); no general guest memory "
            "reads/branches/CFG/calls/div/FP/SSE/MMX/lock/rep/segment/EH; no "
            "05 FramePlan/alloca/local-address-taken; not a complete 03 S2/S3.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a PLACEHOLDER only: it is NOT an "
            "address-taken fact, NOT a final root classification and NOT "
            "product function discovery (the target is not an Entry/Export). "
            "The verified direct calls at .text:0x0048CA3D and .text:0x0048D09A "
            "are seed/identity evidence only. This is still only a probe-only "
            "seed.\n";
    text += "// V2 write ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): 1x I32 stack param, ArgAreaMode::Direct, "
            "Return I32/{EAX} width_bits=32, Cleanup Caller/ret_imm 0/"
            "normal_ret_count 1, this_unused, writes EAX/ECX, flags_read=0, "
            "flags_written from xor, memory_writes = 4 stores (base ECX, disp "
            "0/4/8/12, width 32); code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// Memory-write lowering: age::engine::mem::wr32(base, ea, value) "
            "from core/mem_helper.h (probe-only unchecked helper; no "
            "page-state/protection check, no FaultRecord/fault bridge; module "
            "07 is not wired yet). The host caches the 04 Arena mutable base in "
            "a local pointer and passes it as the first argument of the "
            "generated function; there is no global base and the call site does "
            "not reload one.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v2_real_write_probe_gen; do not edit.\n";
    header += make_input_comment(image, entry, range, length);
    header += "\n";
    header += "#pragma once\n";
    header += "\n";
    header += "#include \"age/contracts/types.h\"\n";
    header += "\n";
    header += "namespace age::engine::generated {\n";
    header += "\n";
    header += result.declaration;
    header += "\n";
    header += "\n";
    header += "}  // namespace age::engine::generated\n";
    return header;
}

std::string make_source(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string source;
    source += "// Generated by age_engine_v2_real_write_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v2_write_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

bool verify_write_facts(const age::engine::codegen::AbiFacts& facts,
                        const char*& what) {
    if (facts.scope != age::engine::codegen::AbiFactsScope::V2WriteLeaf) {
        what = "facts scope is not V2WriteLeaf";
        return false;
    }
    if (facts.entry_live_in.mask() != 0) {
        what = "facts entry_live_in is non-empty";
        return false;
    }
    const age::engine::abi::RegSet expected_writes =
        age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX)
            .with(age::engine::abi::Reg::ECX);
    if (facts.exit_writes != expected_writes) {
        what = "facts exit_writes is not EAX+ECX";
        return false;
    }
    if (facts.flags_read != 0) {
        what = "facts flags_read is non-zero";
        return false;
    }
    if (facts.stack_arg_reads.size() != 1 ||
        !facts.stack_arg_reads[0].ebp_relative ||
        facts.stack_arg_reads[0].ebp_disp != 8 ||
        facts.stack_arg_reads[0].width_bits != 32 ||
        facts.stack_arg_reads[0].written_before_read) {
        what = "facts stack_arg_reads is not the single plain [ebp+8] read";
        return false;
    }
    if (facts.normal_returns.size() != 1 ||
        facts.normal_returns[0].ea != kTargetEa + kTargetLength - 1 ||
        facts.normal_returns[0].ret_imm_bytes != 0 ||
        facts.normal_returns[0].tail_jump) {
        what = "facts normal_returns is not the single plain ret";
        return false;
    }
    static constexpr u32 kExpectedDisps[4] = {0u, 4u, 8u, 12u};
    if (facts.memory_writes.size() != 4) {
        what = "facts memory_writes count is not 4";
        return false;
    }
    for (std::size_t i = 0; i < facts.memory_writes.size(); ++i) {
        const age::engine::codegen::MemoryWrite& write =
            facts.memory_writes[i];
        if (write.base != age::engine::abi::Reg::ECX ||
            write.disp != kExpectedDisps[i] || write.width_bits != 32) {
            what = "facts memory_writes entry does not match base ECX/disp "
                   "0,4,8,12/width 32";
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: age_engine_v2_real_write_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_write.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_write.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_write.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_write.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_write.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }
    std::printf(
        "v2 real write probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_write.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_write.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_write.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_write.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_write.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real write probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    const std::array<std::pair<u32, std::span<const u8>>, 2> call_evidence = {{
        {kCallerCallRva0,
         std::span<const u8>(kExpectedCallerCall0.data(),
                             kExpectedCallerCall0.size())},
        {kCallerCallRva1,
         std::span<const u8>(kExpectedCallerCall1.data(),
                             kExpectedCallerCall1.size())},
    }};
    for (const auto& evidence : call_evidence) {
        if (!verify_evidence(image, evidence.first, evidence.second,
                             "caller call instruction", &error)) {
            return report_failure(make_diagnostic(
                "input", "v2_write.caller_call_evidence", error, kTargetEa));
        }
        const u32 call_ea = kAgeImageBase + evidence.first;
        const u8* bytes = evidence.second.data();
        const u32 rel32 =
            static_cast<u32>(bytes[1]) |
            (static_cast<u32>(bytes[2]) << 8) |
            (static_cast<u32>(bytes[3]) << 16) |
            (static_cast<u32>(bytes[4]) << 24);
        if (call_ea + kCallerCallLength + rel32 != kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_write.caller_call_target",
                "caller call at " + hex32(call_ea) + " does not target " +
                    hex32(kTargetEa),
                kTargetEa));
        }
        std::printf(
            "v2 real write probe generator: direct-call evidence at .text rva "
            "%s [%s] targets %s\n",
            hex32(evidence.first).c_str(),
            hex_bytes(evidence.second).c_str(), hex32(kTargetEa).c_str());
    }

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_write_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    const char* facts_failure = nullptr;
    if (!verify_write_facts(facts, facts_failure)) {
        return report_failure(make_diagnostic(
            "analyze", "v2_write.facts_shape",
            std::string(facts_failure) + " (target 0x4d88b0)", kTargetEa));
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_write_abi_from_facts(
            facts, kTargetEa, &inferred_abi, &diagnostic)) {
        return report_failure(diagnostic);
    }

    const age::engine::abi::CodeRange range{
        kTargetEa, static_cast<guest_ea>(kTargetEa + kTargetLength),
        kProbeModuleId, age::engine::abi::RangeRole::NormalBody};

    ModuleFnDesc root{};
    root.ea = kTargetEa;
    root.module_id = kProbeModuleId;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    root.export_name = nullptr;
    root.ordinal = 0;
    root.has_ordinal = false;
    root.owner = kProbeRootOwner;
    root.rva = target_rva;
    if (image.image_base + root.rva != root.ea || root.ea != kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_write.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_write.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_write.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_write_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_write.emit_empty",
            "generate_v2_write_function returned an empty snippet", kTargetEa));
    }

    const std::string header =
        make_header(image, *entry, range, kTargetLength, result);
    const std::string source =
        make_source(image, *entry, range, kTargetLength, result);

    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        return report_io_failure("cannot create output directory '" +
                                 output_dir.string() + "': " + ec.message());
    }
    if (!write_if_changed(output_dir / "v2_write_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_write_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real write probe generator: generated "
        "v2_write_leaf.h/v2_write_leaf.cpp (real AGE bytes; "
        "sha256=%s; selected_ea=%s; body_length=%u; module=%u; owner=%u; "
        "root_kind=OtherAddressTaken is a probe-only PLACEHOLDER (not an "
        "address-taken fact, not a final root, not product discovery); "
        "params=1xI32 stack; ret=I32/EAX; cleanup=Caller/0; this_unused=true; "
        "writes=EAX+ECX; memory_writes=4 (ECX+0/4/8/12); xor zeroing; "
        "FnId=%u; AbiId=%u; symbol=%s; qualified_symbol=%s; "
        "code_range=[%s,%s); memory=wr32 unchecked helper; base mutable; "
        "flags not materialized; no guest stack; no branches/CFG; no 07 "
        "fault bridge)\n",
        image.sha256.c_str(), hex32(entry->ea).c_str(),
        static_cast<unsigned>(kTargetLength),
        static_cast<unsigned>(entry->module),
        static_cast<unsigned>(entry->root_owner),
        static_cast<unsigned>(entry->id),
        static_cast<unsigned>(entry->abi_id), symbol_short.c_str(),
        result.symbol.c_str(), hex32(range.begin).c_str(),
        hex32(range.end).c_str());
    return 0;
}
