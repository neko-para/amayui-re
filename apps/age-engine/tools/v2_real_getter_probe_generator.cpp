// Module 12 V2 real-AGE getter probe-only generation pipeline
// (design 12 §3.1/§3.4.3, §5; design 03 §3.6 / 04 §3.4, §4.6).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 memory simple-frame leaf. It is NOT product function discovery, NOT a
// final root classification, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x4D7090, 14-byte body
//   55 8B EC 8B 45 08 8B 08 0F B6 41 04 5D C3
// i.e. push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//      movzx eax, byte ptr [ecx+4]; pop ebp; ret
// Semantics: u32(*(u8*)((*(u32*)a0) + 4)) (movzx zero-extends the byte); flags are
// not consumed.
//
// Root evidence: .text:0x004D7650 is a direct call to 0x004D7090 (E8 3B FA FF
// FF). The target is not an Entry/Export. This is NOT address-taken evidence;
// the probe-only root seed uses root_kind OtherAddressTaken only as a
// placeholder (NOT an address-taken fact, NOT a final root classification, NOT
// product function discovery). module id 1 / owner 1 are probe-only AGE
// main-module assignments because 01 manifest / module-id allocation is not
// implemented.
//
// The pipeline is: 03 analyze_v2_memory_facts -> 02
// infer_v2_memory_abi_from_facts -> FunctionTable -> 03
// generate_v2_memory_function. The generated host signature is base-first:
// u32 lift_fn_<module>_<ea>(const std::uint8_t* base, u32 a0); the base is a
// host pointer supplied by the caller (not a guest parameter) and does not
// enter the guest value domain. The 1xI32 stack parameter becomes the host
// parameter u32 a0; the 32-bit general read is lowered to the probe-only
// unchecked age::engine::mem::rd32(base, ea) helper and the movzx byte read
// to age::engine::mem::rd8(base, ea) (zero-extended) in
// src/core/mem_helper.h, which has no global base and is not wired to module
// 07's fault bridge yet. The generator verifies
// the actual target body and the direct-call evidence bytes from the asset
// with rva_to_file_offset (no pin/manifest/asset validation is added) and
// writes only v2_getter_leaf.h/v2_getter_leaf.cpp under the supplied output
// directory (out/gen/v2_getter). It never uses the old emulator/AOT semantics
// or an old .lst as an oracle.
//
// Usage: age_engine_v2_real_getter_probe_gen <asset-path> <output-dir>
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
constexpr guest_ea kTargetEa = 0x004D7090u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 14u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
    0x0F, 0xB6, 0x41, 0x04, 0x5D, 0xC3,
};

// Direct-call evidence: .text:0x004D7650 `call rel32` whose rel32 target is
// 0x004D7090. This is NOT address-taken evidence; the root seed uses
// OtherAddressTaken only as a placeholder.
constexpr u32 kCallSiteRva = 0x000D7650u;
constexpr u32 kCallSiteLength = 5u;
constexpr std::array<u8, kCallSiteLength> kExpectedCallSite = {
    0xE8, 0x3B, 0xFA, 0xFF, 0xFF,
};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_getter_probe";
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
    std::fprintf(stderr, "v2 real getter probe generator: %s\n",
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
    text += "// Semantics: u32(*(u8*)((*(u32*)a0) + 4)) (movzx zero-extends the byte); "
            "flags are not consumed.\n";
    text += "// Direct call evidence: .text:0x004d7650 E8 3B FA FF FF is a "
            "direct call whose rel32 target is 0x004d7090 (verified by the "
            "generator). This is NOT address-taken evidence; the target is "
            "not an Entry/Export.\n";
    text += "// Probe-only V2 memory simple-frame leaf: standard EBP frame, "
            "one stack argument read at [ebp+8], base-first host ABI (const "
            "std::uint8_t* base, then host u32 parameter; base is a host "
            "pointer, not a guest parameter), no guest stack; read-only "
            "32-bit general guest memory reads lowered to "
            "age::engine::mem::rd32(base, ea) and the 8-bit movzx read lowered "
            "to age::engine::mem::rd8(base, ea) (result zero-extended to u32); "
            "no memory writes/branches/calls/div/FP/SSE/MMX/lock/rep/segment/"
            "EH; no 05 FramePlan/alloca/local-address-taken; not a complete 03 "
            "S2/S3.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a placeholder only (NOT an "
            "address-taken fact and NOT a final root classification); this "
            "is not product function discovery. The target is not an "
            "Entry/Export. module/owner 1 are probe-only AGE main-module "
            "assignments.\n";
    text += "// V2 memory ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): 1x I32 stack param, ArgAreaMode::Direct, "
            "Return I32/{EAX}, Cleanup Caller/ret_imm 0, this_unused, writes "
            "EAX/ECX; code range [" + hex32(range.begin) + ", " +
            hex32(range.end) + ").\n";
    text += "// Memory-read lowering: age::engine::mem::rd32(base, ea)/rd8("
            "base, ea) from core/mem_helper.h (probe-only unchecked helpers; "
            "no page-state/protection check, no FaultRecord/fault bridge; "
            "module 07 is not wired yet). The host caches the 04 Arena base in "
            "a local pointer and passes it as the first argument of the "
            "generated function; there is no global base and the call site "
            "does not reload one.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v2_real_getter_probe_gen; do not edit.\n";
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
    source += "// Generated by age_engine_v2_real_getter_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v2_getter_leaf.h\"\n";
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
                     "usage: age_engine_v2_real_getter_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    std::printf(
        "v2 real getter probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real getter probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    if (!verify_evidence(image, kCallSiteRva,
                         std::span<const u8>(kExpectedCallSite.data(),
                                             kExpectedCallSite.size()),
                         "direct call instruction", &error)) {
        return report_failure(
            make_diagnostic("input", "v2_getter.call_site_evidence", error,
                            kTargetEa));
    }
    // The call evidence must actually target the selected EA: next EA plus
    // the little-endian rel32. This only checks the call's target, not an
    // address-taken fact (there is none here).
    const u32 call_rel32 =
        static_cast<u32>(kExpectedCallSite[1]) |
        (static_cast<u32>(kExpectedCallSite[2]) << 8) |
        (static_cast<u32>(kExpectedCallSite[3]) << 16) |
        (static_cast<u32>(kExpectedCallSite[4]) << 24);
    const u32 call_target =
        kAgeImageBase + kCallSiteRva + kCallSiteLength + call_rel32;
    if (call_target != kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_getter.call_target",
            "direct call at RVA " + hex32(kCallSiteRva) + " targets " +
                hex32(call_target) + ", expected " + hex32(kTargetEa),
            kTargetEa));
    }
    std::printf(
        "v2 real getter probe generator: direct call evidence rva %s [%s] "
        "targets %s (not address-taken evidence)\n",
        hex32(kCallSiteRva).c_str(),
        hex_bytes(std::span<const u8>(kExpectedCallSite.data(),
                                      kExpectedCallSite.size()))
            .c_str(),
        hex32(call_target).c_str());

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_memory_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_memory_abi_from_facts(
            facts, kTargetEa, &inferred_abi, &diagnostic)) {
        return report_failure(diagnostic);
    }

    const age::engine::abi::CodeRange range{
        kTargetEa, static_cast<guest_ea>(kTargetEa + kTargetLength),
        kProbeModuleId, age::engine::abi::RangeRole::NormalBody};

    // Probe-only root seed. OtherAddressTaken is a placeholder only: there
    // is no address-taken evidence for this target (it is direct-called at
    // .text:0x004D7650). This is not a final root classification and not
    // product function discovery.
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
            "input", "v2_getter.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_getter.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_getter.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_memory_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_getter.emit_empty",
            "generate_v2_memory_function returned an empty snippet",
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
    if (!write_if_changed(output_dir / "v2_getter_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_getter_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real getter probe generator: generated v2_getter_leaf.h/"
        "v2_getter_leaf.cpp (real AGE bytes; sha256=%s; selected_ea=%s; "
        "body_length=%u; module=%u; owner=%u; "
        "root_kind=OtherAddressTaken placeholder only (no address-taken "
        "evidence; direct call at .text:0x004d7650), probe-only seed, NOT "
        "product function discovery/root classification; "
        "params=1xI32 stack; ret=I32/EAX; cleanup=Caller/0; "
        "this_unused=true; writes=EAX+ECX; FnId=%u; AbiId=%u; "
        "symbol=%s; qualified_symbol=%s; code_range=[%s,%s); memory=rd32+rd8 "
        "unchecked helpers, no 07 fault bridge)\n",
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
