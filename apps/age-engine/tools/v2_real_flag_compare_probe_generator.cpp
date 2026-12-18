// Module 12 V2 real-AGE flag straight-line probe-only generation pipeline
// (design 12 §3.1/§3.4.3, §5; design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 flag straight-line leaf. It is NOT product function discovery, NOT a
// final root classification, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x4D9AA0, 27-byte body (the byte
// sequence listed by the parent has 27 bytes; the actual asset body is 27
// bytes ending in 5D C3):
//   55 8B EC 8B 45 08 8B 08 8B 55 0C 8B 02 8B 09 39 08 1B D2 F7 DA
//   8D 44 12 FF 5D C3
// i.e. push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//      mov edx,[ebp+0Ch]; mov eax,[edx]; mov ecx,[ecx]; cmp [eax],ecx;
//      sbb edx,edx; neg edx; lea eax,[edx+edx-1]; pop ebp; ret
// Semantics: 2*(**second < **first)-1 with the first guest stack argument at
// [ebp+8] and the second at [ebp+0Ch]; u32 return is 1 or 0xFFFFFFFF, and
// equal values also return 0xFFFFFFFF. cmp [eax],ecx is a 32-bit read-only
// memory compare that defines CF; sbb edx,edx reads CF; neg edx writes flags
// (no later consumer); lea eax,[edx+edx-1] is 32-bit arithmetic, not a
// memory read/address-taking form. There are no branches/calls/CFG.
//
// Root evidence: .text:0x004D9B85 pushes the absolute value 0x004D9AA0
// (address-taken). The target is not an Entry/Export and has no direct call;
// OtherAddressTaken has actual address-taken evidence here, but is still
// only a probe-only root seed, not product function discovery/root
// classification. module id 1 / owner 1 are probe-only AGE main-module
// assignments because 01 manifest / module-id allocation is not implemented.
//
// The pipeline is: 03 analyze_v2_flag_facts -> 02
// infer_v2_flag_abi_from_facts -> FunctionTable -> 03
// generate_v2_flag_function. The generated host signature is base-first:
// u32 lift_fn_<module>_<ea>(const std::uint8_t* base, u32 a0, u32 a1); the
// base is a host pointer supplied by the caller (not a guest parameter) and
// does not enter the guest value domain. Read-only 32-bit guest memory reads
// lower to the probe-only unchecked age::engine::mem::rd32(base, ea) helper
// (src/core/mem_helper.h), which loads no global base and is not wired to
// module 07's fault bridge yet. The generator verifies the actual target body
// and the address-taken evidence bytes from the asset with
// rva_to_file_offset (no pin/manifest/asset validation is added) and writes
// only v2_flag_compare_leaf.h/v2_flag_compare_leaf.cpp under the supplied
// output directory (out/gen/v2_flag_compare). It never uses the old
// emulator/AOT semantics or an old .lst as an oracle.
//
// Usage: age_engine_v2_real_flag_compare_probe_gen <asset-path> <output-dir>
//
// Build-tool exit codes (design 12 §5.3): 0 success; 1 generation/input/
// semantic failure; 2 invocation/configuration/IO failure.

#include <algorithm>
#include <array>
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
constexpr guest_ea kTargetEa = 0x004D9AA0u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 27u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
    0x8B, 0x55, 0x0C, 0x8B, 0x02, 0x8B, 0x09, 0x39,
    0x08, 0x1B, 0xD2, 0xF7, 0xDA, 0x8D, 0x44, 0x12,
    0xFF, 0x5D, 0xC3,
};

// Address-taken evidence: .text:0x004D9B85 `push 0x004D9AA0` (parent
// evidence: the function is passed as the qsort comparator). The target is
// not an Entry/Export and has no direct call.
constexpr u32 kAddressTakenRva = 0x000D9B85u;
constexpr u32 kAddressTakenLength = 5u;
constexpr std::array<u8, kAddressTakenLength> kExpectedAddressTaken = {
    0x68, 0xA0, 0x9A, 0x4D, 0x00,
};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_flag_compare_probe";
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
    std::fprintf(stderr, "v2 real flag compare probe generator: %s\n",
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
    text += "// Semantics: 2*(**second < **first)-1 (first guest stack arg at "
            "[ebp+8], second at [ebp+0Ch]); returns 1 or 0xFFFFFFFF; equal "
            "values return 0xFFFFFFFF; no branches.\n";
    text += "// Probe-only V2 flag straight-line leaf: standard EBP frame, "
            "two stack arguments read at [ebp+8]/[ebp+0Ch], base-first host "
            "ABI (const std::uint8_t* base, then host u32 parameters; base is "
            "a host pointer, not a guest parameter), no guest stack; read-only "
            "32-bit general guest memory reads (including cmp [base+disp],r32) "
            "lowered to age::engine::mem::rd32(base, ea) (caller-cached arena "
            "base; no global base; no host pointer in the guest value domain); "
            "CF is read by sbb and CF/ZF are defined by cmp/test/sbb/neg; CF is "
            "materialized only where sbb consumes it; neg writes flags with no "
            "later consumer; lea is 32-bit arithmetic only (no memory read / "
            "address-taking); no memory writes/branches/CFG/calls/div/movzx/"
            "FP/SSE/lock/rep/segment/EH; no 05 FramePlan/alloca/local-address-"
            "taken; not a complete 03 S2/S3.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken backed by the address-taken "
            "evidence at .text:0x004d9b85 (push 0x004d9aa0; parent evidence: "
            "qsort comparator). This is still a probe-only seed, not product "
            "function discovery and not a final root classification; the "
            "target is not an Entry/Export and has no direct call.\n";
    text += "// V2 flag ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): 2x I32 stack params, ArgAreaMode::Direct, "
            "Return I32/{EAX}, Cleanup Caller/ret_imm 0/normal_ret_count 1, "
            "this_unused, writes EAX/ECX/EDX, flags_read=CF, flags_written="
            "CF/ZF; code range [" + hex32(range.begin) + ", " +
            hex32(range.end) + ").\n";
    text += "// Memory-read lowering: age::engine::mem::rd32(base, ea) from "
            "core/mem_helper.h (probe-only unchecked helper; no page-state/"
            "protection check, no FaultRecord/fault bridge; module 07 is not "
            "wired yet). The host caches the 04 Arena base in a local pointer "
            "and passes it as the first argument of the generated function; "
            "there is no global base and the call site does not reload one.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v2_real_flag_compare_probe_gen; do not edit.\n";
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
    source += "// Generated by age_engine_v2_real_flag_compare_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v2_flag_compare_leaf.h\"\n";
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
                     "usage: age_engine_v2_real_flag_compare_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_flag_compare.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }
    std::printf(
        "v2 real flag compare probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_flag_compare.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real flag compare probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    if (!verify_evidence(image, kAddressTakenRva,
                         std::span<const u8>(kExpectedAddressTaken.data(),
                                             kExpectedAddressTaken.size()),
                         "address-taken instruction", &error)) {
        return report_failure(
            make_diagnostic("input", "v2_flag_compare.address_taken_evidence", error,
                            kTargetEa));
    }
    std::printf(
        "v2 real flag compare probe generator: address-taken evidence rva %s "
        "[%s]\n",
        hex32(kAddressTakenRva).c_str(),
        hex_bytes(std::span<const u8>(kExpectedAddressTaken.data(),
                                      kExpectedAddressTaken.size()))
            .c_str());

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_flag_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_flag_abi_from_facts(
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
            "input", "v2_flag_compare.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_flag_compare.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_flag_compare.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_flag_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_flag_compare.emit_empty",
            "generate_v2_flag_function returned an empty snippet",
            kTargetEa));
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
    if (!write_if_changed(output_dir / "v2_flag_compare_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_flag_compare_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real flag compare probe generator: generated "
        "v2_flag_compare_leaf.h/v2_flag_compare_leaf.cpp (real AGE bytes; "
        "sha256=%s; selected_ea=%s; body_length=%u; module=%u; owner=%u; "
        "root_kind=OtherAddressTaken with address-taken evidence, probe-only "
        "seed, NOT product function discovery/root classification; "
        "params=2xI32 stack; ret=I32/EAX; cleanup=Caller/0; "
        "this_unused=true; writes=EAX+ECX+EDX; FnId=%u; AbiId=%u; "
        "symbol=%s; qualified_symbol=%s; code_range=[%s,%s); memory=rd32 "
        "unchecked helper; CF materialized only for sbb; no branches/CFG; no "
        "07 fault bridge)\n",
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
