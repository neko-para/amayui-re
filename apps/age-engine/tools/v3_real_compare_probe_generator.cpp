// Module 12 V3 real-AGE compare CFG probe-only generation pipeline.
//
// This build-time executable generates ONE real AGE function as a probe-only
// V3 CFG leaf. It is NOT product function discovery, NOT a final root
// classification, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x00401000, the length-limited
// signed comparator at the start of .text (NOT memcpy and NOT Entry; Entry
// RVA is 0xEDBDE). Body length 0x76 (118) bytes:
//   push ebp; mov ebp,esp; mov ecx,[ebp+0Ch]; mov edx,[ebp+8];
//   push esi; mov esi,[ebp+10h]; push edi; cmp esi,4; jb tail;
//   loop: mov eax,[edx]; cmp eax,[ecx]; jnz byte_diff; sub esi,4;
//   add ecx,4; add edx,4; cmp esi,4; jnc loop; tail: test esi,esi;
//   jz return0; byte_diff: movzx ...; ...; sar eax,31; or eax,1;
//   two returns. Semantics: equal -> 0; not equal -> (diff >> 31) | 1
//   (1 or -1). The exact bytes are read from the PE via rva_to_file_offset
//   and compared to the expected body (this is identity verification of the
//   probe target, not a pin/manifest/asset validation).
//
// Root evidence: .text:0x00401584 is a direct call `E8 77 FA FF FF` whose
// rel32 target is 0x00401000. This is probe seed evidence only; the target
// is not an Entry/Export, and no address-taken fact is claimed. The root
// uses probe-only module id 1 / owner 1 and root_kind OtherAddressTaken as a
// PLACEHOLDER only: NOT an address-taken fact, NOT the final root
// classification, NOT product function discovery. Module id/owner 1 are
// probe-only AGE main-module assignments because 01 manifest/module-id
// allocation is not implemented.
//
// Pipeline: 03 analyze_v3_cfg_facts -> 02 infer_v3_cfg_abi_from_facts ->
// FunctionTable -> 03 generate_v3_cfg_function. The generated host signature
// is base-first: u32 lift_fn_<module>_<ea>(const std::uint8_t* base, u32 a0,
// u32 a1, u32 a2); the base is a host pointer supplied by the caller (not a
// guest parameter) and does not enter the guest value domain. General
// 32-bit/8-bit guest memory reads are lowered to the probe-only unchecked
// age::engine::mem::rd32(base, ea)/rd8(base, ea) helper
// (src/core/mem_helper.h), which has no global base and is not wired to
// module 07's fault bridge. The generator
// writes only v3_compare_leaf.h/v3_compare_leaf.cpp under the supplied output
// directory (out/gen/v3_compare). It never uses the old emulator/AOT semantics
// or an old .lst as an oracle.
//
// Usage: age_engine_v3_real_compare_probe_gen <asset-path> <output-dir>
//
// Build-tool exit codes: 0 success; 1 generation/input/semantic failure;
// 2 invocation/configuration/IO failure.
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
constexpr guest_ea kTargetEa = 0x00401000u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x76u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x08, 0x56, 0x8B, 0x75,
    0x10, 0x57, 0x83, 0xFE, 0x04, 0x72, 0x14, 0x8B, 0x02, 0x3B, 0x01, 0x75,
    0x12, 0x83, 0xEE, 0x04, 0x83, 0xC1, 0x04, 0x83, 0xC2, 0x04, 0x83, 0xFE,
    0x04, 0x73, 0xEC, 0x85, 0xF6, 0x74, 0x45, 0x0F, 0xB6, 0x02, 0x0F, 0xB6,
    0x39, 0x2B, 0xC7, 0x75, 0x31, 0x83, 0xFE, 0x01, 0x76, 0x36, 0x0F, 0xB6,
    0x42, 0x01, 0x0F, 0xB6, 0x79, 0x01, 0x2B, 0xC7, 0x75, 0x20, 0x83, 0xFE,
    0x02, 0x76, 0x25, 0x0F, 0xB6, 0x42, 0x02, 0x0F, 0xB6, 0x79, 0x02, 0x2B,
    0xC7, 0x75, 0x0F, 0x83, 0xFE, 0x03, 0x76, 0x14, 0x0F, 0xB6, 0x42, 0x03,
    0x0F, 0xB6, 0x49, 0x03, 0x2B, 0xC1, 0xC1, 0xF8, 0x1F, 0x5F, 0x83, 0xC8,
    0x01, 0x5E, 0x5D, 0xC3, 0x5F, 0x33, 0xC0, 0x5E, 0x5D, 0xC3,
};

// Direct-call seed evidence: .text:0x401584 `call rel32` -> 0x401000.
constexpr u32 kCallSiteRva = 0x00001584u;
constexpr u32 kCallSiteLength = 5u;
constexpr std::array<u8, kCallSiteLength> kExpectedCallSite = {
    0xE8, 0x77, 0xFA, 0xFF, 0xFF,
};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v3_compare_probe";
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
    std::fprintf(stderr, "v3 real compare probe generator: %s\n",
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
                               const age::engine::codegen::AbiFacts& facts,
                               u32 length) {
    std::string text;
    text += "// REAL AGE bytes: PE32 x86 asset, SHA-256 " + image.sha256 + ".\n";
    text += "// Selected EA " + hex32(entry.ea) + " (RVA " + hex32(entry.rva) +
            ", body length " + std::to_string(length) + " bytes: " +
            hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                          kExpectedBody.size())) +
            ").\n";
    text += "// Semantics: length-limited signed comparison; equal -> 0, not "
            "equal -> (diff >> 31) | 1 (1 or -1).\n";
    text += "// Probe-only V3 CFG leaf: standard EBP frame, three stack "
            "arguments [ebp+8]/[ebp+0Ch]/[ebp+10h], base-first host ABI (const "
            "std::uint8_t* base, then host u32 parameters; base is a host "
            "pointer, not a guest parameter), no guest stack; callee-saved "
            "push esi/edi and pop edi/esi modeled as function-local save/"
            "restore (no guest stack); read-only 32-bit/8-bit guest memory "
            "reads lowered to age::engine::mem::rd32(base, ea)/rd8(base, ea) "
            "(unchecked helper with the caller-supplied base; no global base); "
            "cmp/test/add/sub/and/or/xor/sar, jcc with CF/ZF, a loop and two "
            "normal returns. No calls, memory writes, locals/LEA/"
            "address-taking, FP/SSE/MMX, lock/rep/segment, EH; no 05 "
            "FramePlan/alloca; not a complete 03 S3.\n";
    text += "// Two normal returns:";
    for (const age::engine::codegen::NormalReturn& ret : facts.normal_returns) {
        text += " " + hex32(ret.ea);
    }
    text += " (both plain ret, ret_imm 0). Flags/CFG: flags_read=" +
            hex32(facts.flags_read) + " flags_written=" +
            hex32(facts.flags_written) + "; " +
            std::to_string(facts.branches.size()) + " direct branches, " +
            std::to_string(facts.cfg_blocks.size()) + " CFG blocks; loop "
            "target evidence is in the CFG facts; CF/ZF-only jcc conditions "
            "and only consumed flag bits are materialized.\n";
    text += "// Callee-saved save/restore facts:";
    for (const age::engine::codegen::SavedRestored& saved :
         facts.saved_restored) {
        const char* reg_name =
            saved.reg == age::engine::abi::Reg::ESI   ? "ESI"
            : saved.reg == age::engine::abi::Reg::EDI ? "EDI"
                                                      : "?";
        text += " reg=" + std::string(reg_name) + " save=" +
                hex32(saved.save_ea) + " restores=";
        for (guest_ea restore : saved.restore_eas) {
            text += hex32(restore) + ",";
        }
    }
    text += "\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken as a PLACEHOLDER; direct call "
            "evidence at .text:0x401584 (E8 77 FA FF FF -> 0x401000) is only "
            "probe seed evidence. NOT an address-taken fact, NOT the final "
            "root classification, NOT product function discovery; the target "
            "is not an Entry/Export.\n";
    text += "// V3 CFG ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): 3x I32 stack params, ArgAreaMode::Direct, "
            "Return I32/{EAX}, Cleanup Caller/ret_imm 0/normal_ret_count 2, "
            "this_unused, writes EAX/ECX/EDX; code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// Memory-read lowering: age::engine::mem::rd32(base, ea)/rd8("
            "base, ea) from core/mem_helper.h (probe-only unchecked helper; "
            "no page-state/protection check, no FaultRecord/fault bridge; "
            "module 07 is not wired). The host caches the 04 Arena base in a "
            "local pointer and passes it as the first argument of the "
            "generated function; there is no global base and the call site "
            "does not reload one.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range,
                        const age::engine::codegen::AbiFacts& facts, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v3_real_compare_probe_gen; do not edit.\n";
    header += make_input_comment(image, entry, range, facts, length);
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
                        const age::engine::abi::CodeRange& range,
                        const age::engine::codegen::AbiFacts& facts, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string source;
    source += "// Generated by age_engine_v3_real_compare_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, facts, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v3_compare_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: age_engine_v3_real_compare_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    std::printf(
        "v3 real compare probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v3 real compare probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    if (!verify_evidence(image, kCallSiteRva,
                         std::span<const u8>(kExpectedCallSite.data(),
                                             kExpectedCallSite.size()),
                         "direct call evidence", &error)) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.call_site_evidence", error, kTargetEa));
    }
    const u32 call_ea = image.image_base + kCallSiteRva;
    const std::int32_t rel32 =
        static_cast<std::int32_t>(static_cast<u32>(kExpectedCallSite[1]) |
                                  (static_cast<u32>(kExpectedCallSite[2]) << 8) |
                                  (static_cast<u32>(kExpectedCallSite[3]) << 16) |
                                  (static_cast<u32>(kExpectedCallSite[4]) << 24));
    const guest_ea call_target =
        static_cast<guest_ea>(call_ea + 5u + static_cast<u32>(rel32));
    if (call_target != kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v3_compare.call_site_target",
            "direct call target " + hex32(call_target) +
                " is not the selected target " + hex32(kTargetEa),
            kTargetEa));
    }
    std::printf(
        "v3 real compare probe generator: direct call evidence EA %s bytes "
        "[%s] -> target %s (seed evidence only)\n",
        hex32(call_ea).c_str(),
        hex_bytes(std::span<const u8>(kExpectedCallSite.data(),
                                      kExpectedCallSite.size()))
            .c_str(),
        hex32(call_target).c_str());

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v3_cfg_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v3_cfg_abi_from_facts(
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
            "input", "v3_compare.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v3_compare.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v3_compare.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v3_cfg_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v3_compare.emit_empty",
            "generate_v3_cfg_function returned an empty snippet", kTargetEa));
    }

    const std::string header =
        make_header(image, *entry, range, facts, kTargetLength, result);
    const std::string source =
        make_source(image, *entry, range, facts, kTargetLength, result);

    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        return report_io_failure("cannot create output directory '" +
                                 output_dir.string() + "': " + ec.message());
    }
    if (!write_if_changed(output_dir / "v3_compare_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v3_compare_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v3 real compare probe generator: generated v3_compare_leaf.h/"
        "v3_compare_leaf.cpp (real AGE bytes; sha256=%s; selected_ea=%s; "
        "body_length=%u; module=%u; owner=%u; root_kind=OtherAddressTaken "
        "placeholder, direct-call seed evidence, probe-only, NOT product "
        "function discovery/root classification; params=3xI32 stack; "
        "ret=I32/EAX; cleanup=Caller/0 normal_ret_count=2; this_unused=true; "
        "writes=EAX+ECX+EDX; FnId=%u; AbiId=%u; symbol=%s; "
        "qualified_symbol=%s; code_range=[%s,%s); returns=%zu; branches=%zu; "
        "cfg_blocks=%zu; saved_restored=%zu; flags_read=%s; flags_written=%s; "
        "memory=rd32/rd8 unchecked helper, no 07 fault bridge)\n",
        image.sha256.c_str(), hex32(entry->ea).c_str(),
        static_cast<unsigned>(kTargetLength),
        static_cast<unsigned>(entry->module),
        static_cast<unsigned>(entry->root_owner),
        static_cast<unsigned>(entry->id),
        static_cast<unsigned>(entry->abi_id), symbol_short.c_str(),
        result.symbol.c_str(), hex32(range.begin).c_str(),
        hex32(range.end).c_str(), facts.normal_returns.size(),
        facts.branches.size(), facts.cfg_blocks.size(),
        facts.saved_restored.size(), hex32(facts.flags_read).c_str(),
        hex32(facts.flags_written).c_str());
    return 0;
}
