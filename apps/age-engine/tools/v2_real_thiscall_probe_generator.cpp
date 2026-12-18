// Module 12 V2 real-AGE thiscall setter probe-only generation pipeline
// (design 12 §3.1/§3.4.3, §5; design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 thiscall straight-line leaf. It is NOT product function discovery, NOT a
// final root classification, and NOT a general generator.
//
// Target (parent-fixed): real AGE function 0x4D49E0. The generator reads and
// byte-checks the actual 25-byte body [0x4D49E0,0x4D49F9) through
// rva_to_file_offset:
//   55 8B EC 8B 45 08 8B 55 0C 89 81 50 01 00 00 89 91 54 01 00 00 5D C2 08 00
// i.e. push ebp; mov ebp,esp; mov eax,[ebp+8]; mov edx,[ebp+0Ch];
//   mov [ecx+150h],eax; mov [ecx+154h],edx; pop ebp; retn 8
// Semantics: this[84]=a2 (offset 0x150), this[85]=a3 (offset 0x154), return
// EAX = a0 (the first stack argument, not 0). It has two I32 stack arguments,
// ECX is the guest this pointer, and the callee pops 8 bytes (thiscall
// Callee cleanup, ret_imm 8). The target has no branch/call/general memory
// read/FP/EH/callee-saved register use and exactly two 32-bit guest stores.
//
// Root: probe-only seed, not Entry/Export. module id 1 / owner 1 are probe-only
// AGE main-module assignments because 01 manifest / module-id allocation is
// not implemented. The generator independently verifies the direct call
// evidence at .text:0x4D5061 and .text:0x4D518A (E8 rel32 targets 0x4D49E0)
// and still does NOT claim a final root classification or product function
// discovery; root_kind=OtherAddressTaken is a probe-only placeholder.
//
// The pipeline is: 03 analyze_v2_this_facts -> 02
// infer_v2_this_abi_from_facts -> FunctionTable -> 03
// generate_v2_this_function. The generated host signature is base-first with
// the guest this argument next, then the two guest stack arguments:
//   u32 lift_fn_<module>_<ea>(std::uint8_t* base, u32 this_ptr, u32 a0, u32 a1);
// base is a host pointer supplied by the caller (not a guest parameter) and
// does not enter the guest value domain. this_ptr maps to the guest ECX this
// pointer (not a stack parameter); a0/a1 receive the two guest stack
// parameters. The CleanupOwner::Callee / ret_imm_bytes 8 metadata is guest
// ABI/function-table metadata only and no guest stack cleanup operation is
// synthesized (there is no 05 stack). The guest stores lower to
// age::engine::mem::wr32(base, ea, value) (src/core/mem_helper.h), which is
// base-first and unchecked and is not wired to module 07's fault bridge yet.
// Guest registers are function-local u32s; flags are not touched by this
// target and are not materialized. The generator verifies the actual target
// body and direct-call evidence from the asset with rva_to_file_offset (no
// pin/manifest/asset validation is added) and writes only
// v2_thiscall_leaf.h/v2_thiscall_leaf.cpp under the supplied output directory
// (out/gen/v2_thiscall). It never uses the old emulator/AOT semantics or an
// old .lst as an oracle.
//
// Usage: age_engine_v2_real_thiscall_probe_gen <asset-path> <output-dir>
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
constexpr guest_ea kTargetEa = 0x004D49E0u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x19u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89,
    0x81, 0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00,
    0x00, 0x5D, 0xC2, 0x08, 0x00,
};

// Direct call seed/identity evidence: these two .text sites are `E8 rel32` and
// both target 0x4D49E0. They are verified against the real asset still without
// claiming product discovery or a final root classification.
constexpr std::array<guest_ea, 2> kDirectCallEas = {0x004D5061u,
                                                    0x004D518Au};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_thiscall_probe";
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
    std::fprintf(stderr, "v2 real thiscall probe generator: %s\n",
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

// Read and verify one direct `call rel32` at an EA. This only checks the call
// bytes the probe cites as seed/identity evidence; it is not asset validation.
bool verify_direct_call(const age::engine::loader::PeImage& image,
                        guest_ea call_ea, guest_ea expected_target,
                        std::string* failure) {
    if (call_ea < image.image_base) {
        *failure = "call EA " + hex32(call_ea) + " is below the image base";
        return false;
    }
    const u32 rva = call_ea - image.image_base;
    const age::engine::loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        *failure = "call EA " + hex32(call_ea) +
                   " is not in an executable section";
        return false;
    }
    u32 offset = 0;
    if (!image.rva_to_file_offset(rva, &offset) ||
        static_cast<u64>(offset) + 5 > image.bytes.size()) {
        *failure = "call EA " + hex32(call_ea) +
                   " cannot be mapped to file bytes";
        return false;
    }
    const std::span<const u8> call(image.bytes.data() + offset, 5);
    if (call[0] != 0xE8) {
        *failure = "call EA " + hex32(call_ea) +
                   " does not hold an E8 direct call; actual [" +
                   hex_bytes(call) + "]";
        return false;
    }
    const u32 rel = static_cast<u32>(call[1]) |
                    (static_cast<u32>(call[2]) << 8) |
                    (static_cast<u32>(call[3]) << 16) |
                    (static_cast<u32>(call[4]) << 24);
    const guest_ea target =
        static_cast<guest_ea>(call_ea + 5u + rel);
    if (target != expected_target) {
        *failure = "direct call at " + hex32(call_ea) + " targets " +
                   hex32(target) + ", not " + hex32(expected_target);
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
    text += "// Semantics: this[84]=a0 (offset 0x150), this[85]=a1 (offset "
            "0x154), return EAX = a0 (I32, the first stack argument); guest "
            "this in ECX, two I32 stack arguments, callee-pop cleanup of 8 "
            "bytes (thiscall).\n";
    text += "// Probe-only V2 thiscall straight-line leaf: standard EBP frame, "
            "ECX this read/used as the store base, two I32 stack-argument "
            "reads at [ebp+8]/[ebp+0Ch], two 32-bit guest stores "
            "mov [ecx+disp],r32, one ret imm16 8; base-first mutable host ABI "
            "(u32 lift_fn_...(std::uint8_t* base, u32 this_ptr, u32 a0, u32 "
            "a1); base is a host pointer, not a guest parameter; this_ptr is "
            "the guest ECX this pointer, not a stack parameter); no guest "
            "stack; guest EAX is returned directly; guest EAX/ECX/EDX are "
            "function-local u32 values. The two guest stack arguments are "
            "received as host parameters; CleanupOwner::Callee / ret_imm_bytes "
            "8 is guest ABI/function-table metadata only and emits no guest "
            "stack cleanup (there is no 05 stack). General 32-bit guest stores "
            "lower to age::engine::mem::wr32(base, ea, value) with the "
            "32-bit wrapping EA (r_ecx + disp) (caller-cached mutable arena "
            "base; no global base; no host pointer in the guest value domain); "
            "no general guest memory reads; no flags are read or written; no "
            "branches/CFG/calls/div/FP/SSE/MMX/lock/rep/segment/EH; no 05 "
            "FramePlan/alloca/local-address-taken; not a complete 03 "
            "S2/S3.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a probe-only placeholder. Direct "
            "call evidence .text:0x4D5061 and .text:0x4D518A (E8 rel32 -> "
            "0x4D49E0) is verified only as seed/identity evidence. This is NOT "
            "a final root classification and NOT product function discovery "
            "(the target is not an Entry/Export).\n";
    text += "// V2 thiscall ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): params_count=3 with params[0] = ECX this "
            "(I32/size 4, Register ECX width 32, is_this=true), params[1]/"
            "params[2] I32 stack params at Stack(0/4), this_loc=Register ECX "
            "width 32 size 4 (this_unused=false), Direct, Return I32/{EAX} "
            "width_bits=32, Cleanup Callee/ret_imm 8/normal_ret_count 1, "
            "writes EAX+EDX (ECX this is read and not written), flags_read=0, "
            "memory_reads=0, memory_writes = 2 stores (base ECX, disp "
            "0x150/0x154, width 32); code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// Memory lowering: age::engine::mem::wr32(base, ea, value) from "
            "core/mem_helper.h (probe-only unchecked helper; no page-state/"
            "protection check, no FaultRecord/fault bridge; module 07 is not "
            "wired yet). The host caches the 04 Arena mutable base in a local "
            "pointer and passes it as the first argument of the generated "
            "function; there is no global base and the call site does not "
            "reload one. Windows is not run here.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header +=
        "// Generated by age_engine_v2_real_thiscall_probe_gen; do not edit.\n";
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
    source +=
        "// Generated by age_engine_v2_real_thiscall_probe_gen; do not edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v2_thiscall_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

bool verify_this_facts(const age::engine::codegen::AbiFacts& facts,
                       const char*& what) {
    if (facts.scope != age::engine::codegen::AbiFactsScope::V2ThisLeaf) {
        what = "facts scope is not V2ThisLeaf";
        return false;
    }
    if (facts.entry_live_in !=
        age::engine::abi::RegSet::of(age::engine::abi::Reg::ECX)) {
        what = "facts entry_live_in is not exactly {ECX}";
        return false;
    }
    const age::engine::abi::RegSet expected_writes =
        age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX)
            .with(age::engine::abi::Reg::EDX);
    if (facts.exit_writes != expected_writes) {
        what = "facts exit_writes is not EAX+EDX";
        return false;
    }
    if (facts.flags_read != 0 || facts.flags_written != 0) {
        what = "facts flags_read/flags_written is non-zero";
        return false;
    }
    if (facts.frame_unknown ||
        facts.stack_base_model !=
            age::engine::codegen::StackBaseModel::EbpFrame) {
        what = "facts frame is not the analyzed standard EbpFrame";
        return false;
    }
    if (facts.stack_arg_reads.size() != 2 ||
        !facts.stack_arg_reads[0].ebp_relative ||
        facts.stack_arg_reads[0].ebp_disp != 8 ||
        facts.stack_arg_reads[0].width_bits != 32 ||
        facts.stack_arg_reads[0].written_before_read ||
        !facts.stack_arg_reads[1].ebp_relative ||
        facts.stack_arg_reads[1].ebp_disp != 12 ||
        facts.stack_arg_reads[1].width_bits != 32 ||
        facts.stack_arg_reads[1].written_before_read) {
        what = "facts stack_arg_reads is not the two plain [ebp+8]/[ebp+0Ch] "
               "reads";
        return false;
    }
    if (facts.normal_returns.size() != 1 ||
        facts.normal_returns[0].ea != kTargetEa + 22u ||
        facts.normal_returns[0].ret_imm_bytes != 8 ||
        facts.normal_returns[0].tail_jump) {
        what = "facts normal_returns is not the single ret imm 8 at +22";
        return false;
    }
    if (!facts.memory_reads.empty()) {
        what = "facts memory_reads is not empty";
        return false;
    }
    if (facts.memory_writes.size() != 2 ||
        facts.memory_writes[0].ea != kTargetEa + 9u ||
        facts.memory_writes[0].base != age::engine::abi::Reg::ECX ||
        facts.memory_writes[0].disp != 0x150u ||
        facts.memory_writes[0].width_bits != 32 ||
        facts.memory_writes[1].ea != kTargetEa + 15u ||
        facts.memory_writes[1].base != age::engine::abi::Reg::ECX ||
        facts.memory_writes[1].disp != 0x154u ||
        facts.memory_writes[1].width_bits != 32) {
        what = "facts memory_writes is not the two ECX stores at +0x150/+0x154";
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: age_engine_v2_real_thiscall_probe_gen "
                     "<asset-path> <output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_thiscall.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }
    std::printf(
        "v2 real thiscall probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_thiscall.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real thiscall probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    for (const guest_ea call_ea : kDirectCallEas) {
        if (!verify_direct_call(image, call_ea, kTargetEa, &error)) {
            return report_failure(make_diagnostic(
                "input", "v2_thiscall.direct_call_evidence", error, kTargetEa));
        }
        std::printf(
            "v2 real thiscall probe generator: direct call evidence at "
            ".text %s -> %s (seed/identity only)\n",
            hex32(call_ea).c_str(), hex32(kTargetEa).c_str());
    }

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_this_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    const char* facts_failure = nullptr;
    if (!verify_this_facts(facts, facts_failure)) {
        return report_failure(make_diagnostic(
            "analyze", "v2_thiscall.facts_shape",
            std::string(facts_failure) + " (target 0x4d49e0)", kTargetEa));
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_this_abi_from_facts(
            facts, kTargetEa, &inferred_abi, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (inferred_abi.this_unused || inferred_abi.this_loc.kind !=
                                        age::engine::abi::Location::Kind::Reg ||
        inferred_abi.this_loc.reg != age::engine::abi::Reg::ECX ||
        inferred_abi.this_loc.reg_width != 32 ||
        inferred_abi.this_loc.size != 4 ||
        inferred_abi.cleanup.owner !=
            age::engine::abi::CleanupOwner::Callee ||
        inferred_abi.cleanup.ret_imm_bytes != 8 ||
        inferred_abi.params_count != 3 || inferred_abi.params.size() != 3 ||
        !inferred_abi.params[0].is_this ||
        inferred_abi.params[0].loc.kind != age::engine::abi::Location::Kind::Reg ||
        inferred_abi.params[0].loc.reg != age::engine::abi::Reg::ECX ||
        inferred_abi.params[0].loc.reg_width != 32 ||
        inferred_abi.params[0].loc.size != 4 ||
        inferred_abi.params[1].index != 1 || inferred_abi.params[1].is_this ||
        inferred_abi.params[1].loc.stack_off != 0 ||
        inferred_abi.params[2].index != 2 || inferred_abi.params[2].is_this ||
        inferred_abi.params[2].loc.stack_off != 4) {
        return report_failure(make_diagnostic(
            "analyze", "v2_thiscall.abi_shape",
            "inferred ABI is not params_count=3 with params[0] ECX this "
            "(is_this=true) + 2x I32 stack params with Callee/ret_imm 8",
            kTargetEa));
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
            "input", "v2_thiscall.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_thiscall.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* this_entry =
        table.find_by_ea(kTargetEa);
    if (this_entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_thiscall.find_entry",
            "FunctionTable::find_by_ea missed the inserted thiscall entry",
            kTargetEa));
    }
    const age::engine::AbiId this_abi_id = this_entry->abi_id;

    // Same-table AbiId guard: insert an explicit 2-stack stdcall shape (no
    // this param) at a separate synthetic EA and assert it does not share the
    // thiscall ABI id merely because both have two I32 stack params. The
    // dummy entry is probe-only test data for this guard.
    age::engine::abi::GuestAbi stdcall_abi = inferred_abi;
    stdcall_abi.params.erase(stdcall_abi.params.begin());
    stdcall_abi.params_count = 2;
    for (std::size_t i = 0; i < stdcall_abi.params.size(); ++i) {
        stdcall_abi.params[i].index = static_cast<age::engine::u16>(i);
        stdcall_abi.params[i].is_this = false;
    }
    stdcall_abi.this_loc = age::engine::abi::Location{};
    stdcall_abi.this_unused = true;
    constexpr guest_ea kGuardDummyEa = 0x70000000u;
    constexpr u32 kGuardDummyModule = 65535u;
    ModuleFnDesc guard_root{};
    guard_root.ea = kGuardDummyEa;
    guard_root.module_id = kGuardDummyModule;
    guard_root.root_kind = age::engine::RootKind::OtherAddressTaken;
    guard_root.export_name = nullptr;
    guard_root.ordinal = 0;
    guard_root.has_ordinal = false;
    guard_root.owner = kProbeRootOwner;
    guard_root.rva = 0u;
    const age::engine::abi::CodeRange guard_range{
        kGuardDummyEa, static_cast<guest_ea>(kGuardDummyEa + kTargetLength),
        kGuardDummyModule, age::engine::abi::RangeRole::NormalBody};
    if (!table.insert(guard_root, stdcall_abi, guard_range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_thiscall.abikey_guard_insert",
            "FunctionTable::insert rejected the stdcall ABI guard entry: " +
                error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* guard_entry =
        table.find_by_ea(kGuardDummyEa);
    if (guard_entry == nullptr || guard_entry->abi_id == this_abi_id ||
        guard_entry->abi_id == age::engine::abi::kUnknownAbi) {
        return report_failure(make_diagnostic(
            "plan", "v2_thiscall.abikey_guard",
            "thiscall (params_count=3, params[0] this) and 2-stack stdcall "
            "shapes unexpectedly shared an AbiId",
            kTargetEa));
    }
    std::printf(
        "v2 real thiscall probe generator: AbiId guard thiscall AbiId=%u "
        "stdcall AbiId=%u (different; this is params[0] in params_count=3)\n",
        static_cast<unsigned>(this_abi_id),
        static_cast<unsigned>(guard_entry->abi_id));

    const age::engine::abi::FunctionEntry* entry =
        table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_thiscall.find_entry_after_guard",
            "FunctionTable::find_by_ea lost the thiscall entry after the "
            "guard insert",
            kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_this_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_thiscall.emit_empty",
            "generate_v2_this_function returned an empty snippet", kTargetEa));
    }
    const std::string expected_declaration =
        "u32 lift_fn_1_004d49e0(std::uint8_t* base, u32 this_ptr, u32 a0, u32 "
        "a1);";
    if (result.declaration != expected_declaration) {
        return report_failure(make_diagnostic(
            "emit", "v2_thiscall.signature",
            "generated host signature is not " + expected_declaration +
                "; got " + result.declaration,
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
    if (!write_if_changed(output_dir / "v2_thiscall_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_thiscall_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real thiscall probe generator: generated "
        "v2_thiscall_leaf.h/v2_thiscall_leaf.cpp (real AGE bytes; "
        "sha256=%s; selected_ea=%s; body_length=%u; module=%u; owner=%u; "
        "root_kind=OtherAddressTaken is a probe-only PLACEHOLDER (direct call "
        "evidence .text:0x4D5061/.text:0x4D518A verified, but not a final root "
        "and not product discovery); this=ECX via this_ptr (GuestAbi.params[0], "
        "is_this=true); params_count=3 (this+2xI32 stack; stack params[1]/"
        "params[2]); ret=I32/EAX (=a0); cleanup=Callee/8 (thiscall, metadata only, "
        "no guest stack op); writes=EAX+EDX; memory_writes=2 (ECX+0x150, "
        "ECX+0x154); FnId=%u; AbiId=%u; symbol=%s; qualified_symbol=%s; "
        "code_range=[%s,%s); memory=wr32 unchecked helper; base mutable; no "
        "guest memory reads; flags not materialized; no guest stack; no "
        "branches/CFG; no 07 fault bridge)\n",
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
