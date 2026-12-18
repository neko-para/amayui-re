// Module 12 V2 real-AGE probe-only FP leaf generation pipeline (design 12
// §3.1/§3.4.3, §5; design 03 §3.10/§3.8/§3.9; design 09 §3.1/§3.2/§8.4).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 FP leaf (module 09 first probe slice). It is NOT product function
// discovery, NOT a final root classification, NOT a complete 09 FP/x87/fenv
// implementation, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x4D9E30. The generator reads and
// byte-checks the actual 24-byte body [0x4D9E30, 0x4D9E48) through
// rva_to_file_offset; the final ret is at 0x4D9E47:
//   55 8B EC 8B 45 08 25 00 00 80 BF 0D 00 00 80 3F 89 45 08 D9 45 08 5D C3
// i.e. push ebp; mov ebp,esp; mov eax,[ebp+8];
//   and eax,0xBF800000; or eax,0x3F800000; mov [ebp+8],eax;
//   fld dword ptr [ebp+8]; pop ebp; ret
//
// Semantics: x = (a0 & 0xBF800000) | 0x3F800000; mov writes x into the guest
// stack-argument slot [ebp+8]; x87 fld dword loads that binary32 bit pattern
// and widens it to double/ST0, which is the guest return value. By
// hand-calculation the mask/or sets the sign bit from a0's bit31 and forces
// the exponent to binary32 1.0 with a zero mantissa, so the result is always
// +1.0 (sign bit clear) or -1.0 (sign bit set). Examples: 0x00000000 -> 1.0,
// 0xFFFFFFFF -> -1.0, 0x3F800000 -> 1.0, 0x80000000 -> -1.0. Note that the
// .c view writes `a1 & 0x80000000 | 0x3F800000`, which is a Hex-Rays misprint:
// the real bytes `25 00 00 80 BF` are `and eax,0xBF800000` (not
// 0x80000000). This generator trusts the real PE bytes and verifies them
// byte-for-byte; it never uses the .c mask, the old emulator/AOT, or an old
// .lst as an oracle.
//
// Root: probe-only seed, not Entry/Export. module id 1 / owner 1 are probe-only
// AGE main-module assignments because 01 manifest / module-id allocation is
// not implemented. root_kind=OtherAddressTaken is only a placeholder: it is
// NOT an address-taken fact, NOT a final root classification and NOT product
// function discovery. The verified direct calls at .text:0x004DD56D and
// .text:0x004DD937 are seed/identity evidence only, not address-taken evidence.
//
// The pipeline is: 03 analyze_v2_fp_facts -> 02
// infer_v2_fp_abi_from_facts -> FunctionTable -> 03 generate_v2_fp_function.
// The generated host signature is base-first:
// double lift_fn_<module>_<ea>(const std::uint8_t* base, u32 a0); base is a
// host pointer supplied by the caller (not a guest parameter, unused by this
// target and allowed to be nullptr) and does not enter the guest value domain.
// Guest [ebp+8] is a local u32 initialized from a0; `mov [ebp+8],eax` updates
// that local (no guest stack and no guest memory). `fld dword [ebp+8]` takes
// the 32-bit pattern, bit-casts it to host float via std::bit_cast (the
// wrapper supplies <bit>) and widens to host double. The guest ST0 return maps
// to the host double return; this is the narrow probe-only mapping. This slice
// does not model fenv/MXCSR/x87 stack state, does not emit 09 FP helpers, does
// not emit 07 fault sites, and is not a complete 09 FP implementation. Flags
// written by and/or are facts only, are never consumed and are not
// materialized. The generator verifies the actual target body and the
// direct-call bytes from the asset with rva_to_file_offset (no
// pin/manifest/asset validation is added) and writes only v2_fp_leaf.h/
// v2_fp_leaf.cpp under the supplied output directory (out/gen/v2_fp). It
// never uses the old emulator/AOT semantics or an old .lst as an oracle.
//
// Usage: age_engine_v2_real_fp_probe_gen <asset-path> <output-dir>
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
constexpr guest_ea kTargetEa = 0x004D9E30u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x18u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x25, 0x00,
    0x00, 0x80, 0xBF, 0x0D, 0x00, 0x00, 0x80, 0x3F,
    0x89, 0x45, 0x08, 0xD9, 0x45, 0x08, 0x5D, 0xC3,
};

// Direct-call seed evidence (not address-taken evidence). Both .text call
// sites are `call rel32` to 0x4D9E30. This probe only cites the two direct
// calls it byte-checks.
struct CallEvidence {
    u32 rva;
    std::array<u8, 5> bytes;
};
constexpr std::array<CallEvidence, 2> kCallerCalls = {{
    {0x000DD56Du, {0xE8, 0xBE, 0xC8, 0xFF, 0xFF}},
    {0x000DD937u, {0xE8, 0xF4, 0xC4, 0xFF, 0xFF}},
}};
constexpr u32 kCallerCallLength = 5u;

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_fp_probe";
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
    std::fprintf(stderr, "v2 real fp probe generator: %s\n", reason.c_str());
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
            "; ret at " + hex32(static_cast<u32>(entry.ea + length - 1)) +
            ").\n";
    text += "// Semantics: x = (a0 & 0xBF800000) | 0x3F800000; mov writes x to "
            "the guest stack-argument slot [ebp+8]; x87 fld dword loads that "
            "binary32 bit pattern and widens it to double/ST0 (guest return). "
            "The result is +1.0 when a0 bit31 is clear and -1.0 when set "
            "(0x00000000->1.0, 0xFFFFFFFF->-1.0, 0x3F800000->1.0, "
            "0x80000000->-1.0).\n";
    text += "// .c mask difference: the .c view writes `a1 & 0x80000000 | "
            "0x3F800000`, but the real bytes `25 00 00 80 BF` decode as "
            "`and eax,0xBF800000` (not 0x80000000), followed by `0D 00 00 80 "
            "3F` = `or eax,0x3F800000`. This generator verifies and uses the "
            "real PE bytes, never the .c mask or old emulator/AOT/.lst.\n";
    text += "// Probe-only V2 FP leaf (module 09 first probe slice): standard EBP "
            "frame, one I32 stack argument read at [ebp+8], 32-bit "
            "mov/and/or, the arg-slot write [ebp+8] modeled as a local (not "
            "guest memory), one x87 fld dword [ebp+8], base-first host ABI "
            "(double lift_fn_...(const std::uint8_t* base, u32 a0); base is a "
            "host pointer, not a guest parameter, unused here and may be "
            "nullptr), no guest stack; guest ST0 return mapped to host double. "
            "This is the narrow probe-only mapping: no fenv/MXCSR/x87 stack "
            "model, no x87 arithmetic, no complete 09 FP implementation. fld "
            "dword uses bit_cast<float> + widening to double (exact for "
            "finite/inf/zero; NaN payload is host-defined and not claimed). "
            "The target mask yields only +/-1.0. Flags written by and/or are "
            "facts only and no instruction consumes flags (not materialized "
            "and not returned); no guest memory/branches/CFG/calls/locals/LEA/"
            "div/SSE/MMX/prefixes/EH; no 05 FramePlan; no 09 FP helper and no "
            "07 fault bridge are wired.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a PLACEHOLDER only: it is NOT an "
            "address-taken fact, NOT a final root classification and NOT "
            "product function discovery (the target is not an Entry/Export). "
            "The verified direct calls at .text:0x004DD56D and "
            ".text:0x004DD937 are seed/identity evidence only. This is still "
            "only a probe-only seed.\n";
    text += "// V2 FP ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): 1x I32 stack param, ArgAreaMode::Direct, "
            "Return F64/ST0 width_bits=64 (host double), Cleanup Caller/"
            "ret_imm 0/normal_ret_count 1, this_unused, writes EAX+ST0 (the "
            "arg-slot write is not guest memory), flags_read=0, flags_written "
            "from and/or; code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// This generated source is linked with only the contracts header "
            "and <bit>; there is no guest memory, no g_base/set_base, no "
            "age::engine::mem helper, no 09 FP helper and no 07 fault site for "
            "this target. The generated host function returns the guest ST0 "
            "value as host double.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v2_real_fp_probe_gen; do not edit.\n";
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
    source += "// Generated by age_engine_v2_real_fp_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include <bit>\n";
    source += "#include \"v2_fp_leaf.h\"\n";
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
                     "usage: age_engine_v2_real_fp_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_fp.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }
    std::printf("v2 real fp probe generator: loaded real AGE asset SHA-256 %s\n",
                image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_fp.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real fp probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    for (const CallEvidence& call : kCallerCalls) {
        if (!verify_evidence(
                image, call.rva,
                std::span<const u8>(call.bytes.data(), call.bytes.size()),
                "caller call instruction", &error)) {
            return report_failure(make_diagnostic(
                "input", "v2_fp.caller_call_evidence", error, kTargetEa));
        }
        const u32 call_ea = kAgeImageBase + call.rva;
        const u32 rel32 = static_cast<u32>(call.bytes[1]) |
                          (static_cast<u32>(call.bytes[2]) << 8) |
                          (static_cast<u32>(call.bytes[3]) << 16) |
                          (static_cast<u32>(call.bytes[4]) << 24);
        if (call_ea + kCallerCallLength + rel32 != kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_fp.caller_call_target",
                "caller call at " + hex32(call_ea) + " does not target " +
                    hex32(kTargetEa),
                kTargetEa));
        }
        std::printf(
            "v2 real fp probe generator: direct-call evidence at .text rva "
            "%s [%s] targets %s\n",
            hex32(call.rva).c_str(),
            hex_bytes(std::span<const u8>(call.bytes.data(),
                                          call.bytes.size()))
                .c_str(),
            hex32(kTargetEa).c_str());
    }

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_fp_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_fp_abi_from_facts(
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
            "input", "v2_fp.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_fp.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_fp.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_fp_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_fp.emit_empty",
            "generate_v2_fp_function returned an empty snippet",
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
    if (!write_if_changed(output_dir / "v2_fp_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_fp_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real fp probe generator: generated v2_fp_leaf.h/v2_fp_leaf.cpp "
        "(real AGE bytes; sha256=%s; selected_ea=%s; body_length=%u; "
        "module=%u; owner=%u; root_kind=OtherAddressTaken is a probe-only "
        "PLACEHOLDER (not an address-taken fact, not a final root, not product "
        "discovery); params=1xI32 stack; ret=F64/ST0 (host double); "
        "cleanup=Caller/0; this_unused=true; writes=EAX+ST0; "
        "mov/and/or/fld dword; FnId=%u; AbiId=%u; symbol=%s; "
        "qualified_symbol=%s; code_range=[%s,%s); no guest memory; no guest "
        "stack; flags not materialized; no branches/CFG; no 09 FP helper; no "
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
