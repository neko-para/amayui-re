// Module 12 V2 real-AGE I64 straight-line probe-only generation pipeline
// (design 12 §3.1/§3.4.3, §5; design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 I64 straight-line leaf. It is NOT product function discovery, NOT a
// final root classification, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x4D7100. The parent text described
// the range as about [0x4D7100, 0x4D7186) / 0x86 = 134 bytes, but the actual
// asset body (with its ret at 0x4D7186) and the .lst body are 0x87 = 135
// bytes. The generator reads and byte-checks the actual 135-byte body through
// rva_to_file_offset:
//   55 8B EC 8B 45 08 8B 08 0F B6 41 0D 99 0F A4 C2 08 ...
// i.e. push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//   movzx eax, byte ptr [ecx+0Dh]; cdq; shld edx,eax,8; push esi;
//   shl eax,8; mov esi,eax; ...; pop edi; pop esi; pop ebp; ret
// The real code assembles the bytes at block offsets 6..13 into EDX:EAX
// (b13 is the most significant byte, b6 the least significant):
//   value = b13<<56 | b12<<48 | ... | b7<<8 | b6.
// The .lst/.c prototype says `int` (I32/EAX), but the machine code defines
// both EAX and EDX and the direct caller at .text:0x4D7674 consumes both:
// 0x4D767A mov [ebp-0x2C],eax and 0x4D767D mov [ebp-0x28],edx save EAX/EDX.
// The semantic return is therefore I64/EDX:EAX, not int; the .c prototype is
// never used as an ABI source.
//
// Root: probe-only seed, not Entry/Export. module id 1 / owner 1 are probe-only
// AGE main-module assignments because 01 manifest / module-id allocation is
// not implemented. root_kind=OtherAddressTaken is only a placeholder: it is
// NOT an address-taken fact, NOT a final root classification and NOT product
// function discovery. The verified caller EDX use is return-value evidence
// only, not address-taken evidence.
//
// The pipeline is: 03 analyze_v2_i64_facts -> 02
// infer_v2_i64_abi_from_facts -> FunctionTable -> 03
// generate_v2_i64_function. The generated host signature is base-first:
// u64 lift_fn_<module>_<ea>(const std::uint8_t* base, u32 a0); the base is a
// host pointer supplied by the caller (not a guest parameter) and does not
// enter the guest value domain. Read-only 32-bit/8-bit guest memory reads
// lower to the probe-only unchecked age::engine::mem::rd32(base, ea)/
// rd8(base, ea) helpers (src/core/mem_helper.h), which load no global base and
// are not wired to module 07's fault bridge yet. Guest ESI/EDI are
// function-local save/restore values (no guest stack/EBP/ESP); the guest
// EDX:EAX pair is returned as host u64. The generator verifies the actual
// target body and the direct-caller bytes from the asset with
// rva_to_file_offset (no pin/manifest/asset validation is added) and writes
// only v2_i64_leaf.h/v2_i64_leaf.cpp under the supplied output directory
// (out/gen/v2_i64). It never uses the old emulator/AOT semantics or an old
// .lst as an oracle.
//
// Usage: age_engine_v2_real_i64_probe_gen <asset-path> <output-dir>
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
constexpr guest_ea kTargetEa = 0x004D7100u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x87u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
    0x0F, 0xB6, 0x41, 0x0D, 0x99, 0x0F, 0xA4, 0xC2,
    0x08, 0x56, 0xC1, 0xE0, 0x08, 0x8B, 0xF0, 0x0F,
    0xB6, 0x41, 0x0C, 0x57, 0x8B, 0xFA, 0x99, 0x0B,
    0xF0, 0x0F, 0xB6, 0x41, 0x0B, 0x0B, 0xFA, 0x0F,
    0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
    0xF0, 0x0F, 0xB6, 0x41, 0x0A, 0x0B, 0xFA, 0x0F,
    0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
    0xF0, 0x0F, 0xB6, 0x41, 0x09, 0x0B, 0xFA, 0x0F,
    0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
    0xF0, 0x0F, 0xB6, 0x41, 0x08, 0x0B, 0xFA, 0x0F,
    0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
    0xF0, 0x0F, 0xB6, 0x41, 0x07, 0x0B, 0xFA, 0x0F,
    0xA4, 0xF7, 0x08, 0x99, 0xC1, 0xE6, 0x08, 0x0B,
    0xF0, 0x0F, 0xB6, 0x41, 0x06, 0x0B, 0xFA, 0x0F,
    0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
    0xC6, 0x0B, 0xD7, 0x5F, 0x5E, 0x5D, 0xC3,
};

// Return-value evidence (not address-taken evidence). .text:0x4D7674 is
// `call rel32` to 0x4D7100 (E8 87 FA FF FF). After the call the caller first
// executes `push esi` at .text:0x4D7679 (push does not change EAX/EDX), then
// stores EAX at .text:0x4D767A (89 45 D4) and EDX at .text:0x4D767D
// (89 55 D8), consuming both halves of the return (EDX high half consumed).
constexpr u32 kCallerCallRva = 0x000D7674u;
constexpr u32 kCallerCallLength = 5u;
constexpr std::array<u8, kCallerCallLength> kExpectedCallerCall = {
    0xE8, 0x87, 0xFA, 0xFF, 0xFF,
};
constexpr u32 kCallerSaveEaxRva = 0x000D767Au;
constexpr u32 kCallerSaveEaxLength = 3u;
constexpr std::array<u8, kCallerSaveEaxLength> kExpectedCallerSaveEax = {
    0x89, 0x45, 0xD4,
};
constexpr u32 kCallerSaveEdxRva = 0x000D767Du;
constexpr u32 kCallerSaveEdxLength = 3u;
constexpr std::array<u8, kCallerSaveEdxLength> kExpectedCallerSaveEdx = {
    0x89, 0x55, 0xD8,
};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_i64_probe";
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
    std::fprintf(stderr, "v2 real I64 probe generator: %s\n",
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
    text += "// Semantics: block = *(u32*)a0; the bytes at block offsets 6..13 "
            "are assembled into a 64-bit value with b13 most significant and "
            "b6 least significant: value = b13<<56 | b12<<48 | b11<<40 | "
            "b10<<32 | b9<<24 | b8<<16 | b7<<8 | b6. It is returned in "
            "EDX:EAX (I64); e.g. b6..b13 = 01..08 gives 0x0807060504030201. "
            "The .lst/.c prototype says int, but the real machine code and "
            "the direct caller at .text:0x004D7674 (0x4D767A stores EAX; "
            "0x4D767D stores EDX) show the semantic return is I64/EDX:EAX, "
            "not int; the .c prototype is not used as an ABI source.\n";
    text += "// Probe-only V2 I64 straight-line leaf: standard EBP frame, one "
            "I32 stack argument read at [ebp+8], base-first host ABI "
            "(u64 lift_fn_...(const std::uint8_t* base, u32 a0); base is a "
            "host pointer, not a guest parameter), no guest stack; guest "
            "EDX:EAX is mapped to the host u64 return; cdq sign-extends EAX "
            "into EDX; shl/shld/or are 32-bit wrapping operations with x86 "
            "count masking; callee-saved ESI/EDI are function-local save/"
            "restore values (no guest push/pop stack); read-only 32-bit "
            "[base+disp] and 8-bit movzx byte [base+disp] guest memory reads "
            "lower to age::engine::mem::rd32(base, ea)/rd8(base, ea) "
            "(caller-cached arena base; no global base; no host pointer in "
            "the guest value domain); flags written by shl/shld/or are facts "
            "only and no instruction consumes flags (not materialized and not "
            "returned); no memory writes/branches/CFG/calls/div/FP/SSE/MMX/"
            "lock/rep/segment/EH; no 05 FramePlan/alloca/local-address-taken; "
            "not a complete 03 S2/S3.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a PLACEHOLDER only: it is NOT "
            "an address-taken fact, NOT a final root classification and NOT "
            "product function discovery (the target is not an Entry/Export). "
            "The verified direct-caller EDX use is return-value evidence only. "
            "This is still only a probe-only seed.\n";
    text += "// V2 I64 ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): 1x I32 stack param, ArgAreaMode::Direct, "
            "Return I64/{EAX,EDX} width_bits=64 (EDX:EAX), Cleanup "
            "Caller/ret_imm 0/normal_ret_count 1, this_unused, writes "
            "EAX/ECX/EDX (saved/restored ESI/EDI are not clobbers), "
            "flags_read=0, flags_written from shl/shld/or; code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// Memory-read lowering: age::engine::mem::rd32(base, ea)/"
            "rd8(base, ea) from core/mem_helper.h (probe-only unchecked "
            "helpers; no page-state/protection check, no FaultRecord/fault "
            "bridge; module 07 is not wired yet). The host caches the 04 "
            "Arena base in a local pointer and passes it as the first "
            "argument of the generated function; there is no global base and "
            "the call site does not reload one.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v2_real_i64_probe_gen; do not edit.\n";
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
    source += "// Generated by age_engine_v2_real_i64_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v2_i64_leaf.h\"\n";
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
                     "usage: age_engine_v2_real_i64_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_i64.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }
    std::printf(
        "v2 real I64 probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real I64 probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    if (!verify_evidence(
            image, kCallerCallRva,
            std::span<const u8>(kExpectedCallerCall.data(),
                                kExpectedCallerCall.size()),
            "caller call instruction", &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.caller_call_evidence", error, kTargetEa));
    }
    if (!verify_evidence(
            image, kCallerSaveEaxRva,
            std::span<const u8>(kExpectedCallerSaveEax.data(),
                                kExpectedCallerSaveEax.size()),
            "caller EAX store instruction", &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.caller_save_eax_evidence", error, kTargetEa));
    }
    if (!verify_evidence(
            image, kCallerSaveEdxRva,
            std::span<const u8>(kExpectedCallerSaveEdx.data(),
                                kExpectedCallerSaveEdx.size()),
            "caller EDX store instruction", &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.caller_save_edx_evidence", error, kTargetEa));
    }
    const u32 call_ea = kAgeImageBase + kCallerCallRva;
    const u32 rel32 =
        static_cast<u32>(kExpectedCallerCall[1]) |
        (static_cast<u32>(kExpectedCallerCall[2]) << 8) |
        (static_cast<u32>(kExpectedCallerCall[3]) << 16) |
        (static_cast<u32>(kExpectedCallerCall[4]) << 24);
    if (call_ea + kCallerCallLength + rel32 != kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_i64.caller_call_target",
            "caller call at " + hex32(call_ea) + " does not target " +
                hex32(kTargetEa),
            kTargetEa));
    }
    std::printf(
        "v2 real I64 probe generator: return-value evidence call rva %s [%s] "
        "target %s; caller stores EAX at rva %s [%s] and EDX at rva %s [%s] "
        "(EDX high half consumed)\n",
        hex32(kCallerCallRva).c_str(),
        hex_bytes(std::span<const u8>(kExpectedCallerCall.data(),
                                      kExpectedCallerCall.size()))
            .c_str(),
        hex32(kTargetEa).c_str(), hex32(kCallerSaveEaxRva).c_str(),
        hex_bytes(std::span<const u8>(kExpectedCallerSaveEax.data(),
                                      kExpectedCallerSaveEax.size()))
            .c_str(),
        hex32(kCallerSaveEdxRva).c_str(),
        hex_bytes(std::span<const u8>(kExpectedCallerSaveEdx.data(),
                                      kExpectedCallerSaveEdx.size()))
            .c_str());

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_i64_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_i64_abi_from_facts(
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
            "input", "v2_i64.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_i64.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_i64.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_i64_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_i64.emit_empty",
            "generate_v2_i64_function returned an empty snippet",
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
    if (!write_if_changed(output_dir / "v2_i64_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_i64_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real I64 probe generator: generated "
        "v2_i64_leaf.h/v2_i64_leaf.cpp (real AGE bytes; "
        "sha256=%s; selected_ea=%s; body_length=%u (135 bytes; parent text "
        "said ~134); module=%u; owner=%u; root_kind=OtherAddressTaken is a "
        "probe-only PLACEHOLDER (not an address-taken fact, not a final "
        "root, not product discovery); params=1xI32 stack; ret=I64/EDX:EAX "
        "(not int); cleanup=Caller/0; this_unused=true; writes=EAX+ECX+EDX; "
        "ESI/EDI saved/restored; FnId=%u; AbiId=%u; symbol=%s; "
        "qualified_symbol=%s; code_range=[%s,%s); memory=rd32/rd8 unchecked "
        "helpers; cdq/shl/shld/or; flags not materialized; no guest stack; "
        "no branches/CFG; no 07 fault bridge)\n",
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
