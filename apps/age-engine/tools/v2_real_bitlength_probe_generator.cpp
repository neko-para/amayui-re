// Module 12 V2 real-AGE bit-length frameless CFG probe-only generation
// pipeline (design 12 §3.1/§3.4.3, §5; design 02 §2.4.3/§4.1; design 03
// §3.6/§3.8/§3.9; design 04 §3.4).
//
// This build-time executable generates ONE real AGE function as a probe-only
// V2 single-ECX frameless CFG leaf with `inc r32` support. It is NOT product
// function discovery, NOT a final root classification, NOT a general fastcall
// generator, and NOT a call-site/method-slot fastcall-vs-thiscall classifier.
// It implements the
// probe-only **single Register ECX parameter equivalence class**: a
// single-argument fastcall and a zero-stack-argument thiscall have identical
// behavior for this shape and are deliberately not distinguished. Corpus
// research (`.tmp/age-engine/fastcall-corpus-research.md`) found that most
// `__fastcall` annotations in the corpus are actually thiscall/single-ECX;
// the only separate true two-register case is 0x4DCD50 (ECX/EDX independent
// float*; caller-clean stack args; possibly custom/usercall), which is NOT
// implemented by this probe.
//
// Target (parent-fixed): real AGE function 0x4E4810. The generator reads and
// byte-checks the actual 12-byte body [0x4E4810,0x4E481C) through
// rva_to_file_offset:
//   33 C0 85 C9 74 05 40 D1 E9 75 FB C3
// i.e. xor eax,eax; test ecx,ecx; jz ret;
//   loop: inc eax; shr ecx,1; jnz loop; ret
// Semantics: EAX = bit-length of ECX; 0->0, 1->1, 2->2, 3->2, 4->3,
// 0xFFFFFFFF->32. The one incoming ECX value is the single Register ECX
// parameter (is_this=false, this_unused=false because the target reads ECX,
// this_loc absent in the canonical ABI, cleanup Caller/0) and is used as a
// typed integer value; it is modified by the loop. No fastcall-vs-thiscall
// classification is inferred from the facts.
// The function is frameless: no EBP prologue/epilogue, no stack frame, no
// guest stack, no guest memory, no calls/FP/EH/callee-saved; flags ZF is
// consumed by jz/jnz and CF/ZF are recorded as written facts (INC writes
// ZF/PF/AF/SF/OF but not CF; SHR writes CF+ZF; XOR/TEST write CF+ZF). The plain
// ret has no immediate (ret_imm_bytes 0, Caller cleanup).
//
// Root: probe-only seed, not Entry/Export. module id 1 / owner 1 are probe-only
// AGE main-module assignments because 01 manifest / module-id allocation is not
// implemented. The generator independently verifies the direct call evidence at
// .text:0x4E3054, 0x4E3287, 0x4E5E24, 0x4E5E47, 0x4E623E and 0x4E6256
// (E8 rel32 targets 0x4E4810) and still does NOT claim a final root
// classification or product function discovery;
// root_kind=OtherAddressTaken is a probe-only placeholder (the target has no
// address-taken evidence).
//
// The pipeline is: 03 analyze_v2_fastcall_facts -> 02
// infer_v2_fastcall_abi_from_facts -> FunctionTable -> 03
// generate_v2_fastcall_function. The generated host signature is base-first
// with the single Register ECX parameter as the only guest argument:
//   u32 lift_fn_<module>_<ea>(std::uint8_t* base, u32 a0);
// base is a host pointer supplied by the caller (not a guest parameter) and
// does not enter the guest value domain; this target reads no memory, so base
// is unused. a0 maps to guest ECX. The inferred ABI has params_count=1 with
// params[0] = I32/size 4 at Register ECX (width 32, size 4, is_this=false),
// this_unused=false (target reads ECX), this_loc absent in the canonical
// result, ArgAreaMode::Direct, Return I32/EAX, Cleanup{Caller,0,unique,1},
// writes=facts.exit_writes (EAX+ECX). this_loc/this_unused are metadata,
// not AbiKey fields: an equivalent zero-stack thiscall metadata form
// (informational this_loc Register ECX with the same single-ECX params) shares
// this AbiId. A 2-stack thiscall (0x4D49E0) and a 2-stack stdcall (0x4D1820)
// still get different AbiIds. The guard asserts exactly that (and allows the
// single-ECX/fastcall-vs-zero-stack-thiscall equality).
//
// The generated body has no EBP/ESP/guest stack, no guest memory helper, no
// global base, no host pointer and no call; CFG labels/goto are used for the
// loop and ZF is materialized where the CFG consumes it. The generator verifies
// the actual target body and direct-call evidence from the asset with
// rva_to_file_offset (no pin/manifest/asset validation is added) and writes
// only v2_bitlength_leaf.h/v2_bitlength_leaf.cpp under the supplied output
// directory (out/gen/v2_bitlength). It never uses the old emulator/AOT
// semantics or an old .lst as an oracle.
//
// Usage: age_engine_v2_real_bitlength_probe_gen <asset-path> <output-dir>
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
#include "codegen/ir.h"
#include "codegen/leaf_codegen.h"
#include "loader/pe_image.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

constexpr u32 kAgeImageBase = 0x400000u;
constexpr guest_ea kTargetEa = 0x004E4810u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x0Cu;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x33, 0xC0, 0x85, 0xC9, 0x74, 0x05, 0x40, 0xD1, 0xE9, 0x75, 0xFB, 0xC3,
};

// Direct call seed/identity evidence: these six .text sites are `E8 rel32` and
// all target 0x4E4810. They are verified against the real asset still without
// claiming product discovery or a final root classification.
constexpr std::array<guest_ea, 6> kDirectCallEas = {
    0x004E3054u, 0x004E3287u, 0x004E5E24u,
    0x004E5E47u, 0x004E623Eu, 0x004E6256u,
};
constexpr guest_ea kJzEa = kTargetEa + 4u;
constexpr guest_ea kJnzEa = kTargetEa + 9u;
constexpr guest_ea kLoopEa = kTargetEa + 6u;
constexpr guest_ea kRetEa = kTargetEa + 11u;

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v2_bitlength_probe";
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
    std::fprintf(stderr, "v2 real bitlength probe generator: %s\n",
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
    const guest_ea target = static_cast<guest_ea>(call_ea + 5u + rel);
    if (target != expected_target) {
        *failure = "direct call at " + hex32(call_ea) + " targets " +
                   hex32(target) + ", not " + hex32(expected_target);
        return false;
    }
    return true;
}

std::string make_input_comment(const age::engine::loader::PeImage& image,
                               const age::engine::abi::FunctionEntry& entry,
                               const age::engine::abi::CodeRange& range, u32 length) {
    std::string text;
    text += "// REAL AGE bytes: PE32 x86 asset, SHA-256 " + image.sha256 + ".\n";
    text += "// Selected EA " + hex32(entry.ea) + " (RVA " + hex32(entry.rva) +
            ", body length " + std::to_string(length) + " bytes: " +
            hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                          kExpectedBody.size())) +
            "); plain ret at " + hex32(kRetEa) + ".\n";
    text += "// Semantics: EAX = bit-length of ECX (0->0, 1->1, 2->2, 3->2, "
            "4->3, 0xFFFFFFFF->32); ECX is the single Register ECX "
            "parameter of the probe-only single-ECX equivalence class "
            "(single-argument fastcall and zero-stack thiscall are "
            "behavior-equivalent and not distinguished), one I32/size 4 "
            "parameter at Register ECX width 32, is_this=false, "
            "this_unused=false (the target reads ECX), canonical this_loc "
            "absent; frameless (no EBP frame/prologue), no stack "
            "arguments/frame/guest stack, no guest memory, no call, no "
            "FP/EH/callee-saved; plain ret with ret_imm_bytes 0/Caller "
            "cleanup.\n";
    text += "// Probe-only V2 single-ECX frameless CFG leaf: base-first mutable "
            "host ABI u32 lift_fn_...(std::uint8_t* base, u32 a0); base is a "
            "host pointer, not a guest parameter and is unused because this "
            "target has no memory; a0 maps to guest ECX. This is not a general "
            "fastcall classification; the corpus 0x4DCD50 two-register "
            "special case is not implemented. Guest EAX/ECX/EDX are "
            "function-local u32s; EAX/EDX start at 0 and ECX from a0. CFG "
            "labels/goto implement the bit-length loop; flags CF/ZF are "
            "recorded as facts and materialized only where the CFG consumes "
            "them (ZF for jz/jnz; INC is u32+1 with wraparound and writes ZF "
            "but leaves CF unchanged; SHR is a logical right shift with the "
            "x86 0x1F count mask and leaves flags unchanged for count 0). No "
            "g_base, no host "
            "pointer in the guest value domain, no guest stack/helper call, no "
            "07 fault bridge. base-first/unchecked memory helpers are not used "
            "by this target.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a probe-only placeholder. Direct "
            "call evidence .text:0x4E3054, 0x4E3287, 0x4E5E24, 0x4E5E47, "
            "0x4E623E and 0x4E6256 (E8 rel32 -> 0x4E4810) is verified only as "
            "seed/identity evidence. This is NOT "
            "a final root classification, NOT a general fastcall/thiscall "
            "classification and NOT product function discovery (the target is "
            "not an Entry/Export; no address-taken evidence).\n";
    text += "// V2 single-ECX ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): params_count=1 with params[0] = I32/size 4 "
            "at Register ECX (width 32, size 4, is_this=false), "
            "this_unused=false (target reads ECX), this_loc absent in the "
            "canonical result, ArgAreaMode Direct, Return I32/{EAX} "
            "width_bits=32, Cleanup Caller/ret_imm 0/normal_ret_count 1, "
            "writes=facts.exit_writes (EAX+ECX), flags_read=ZF, "
            "flags_written=CF+ZF, memory_reads=0, memory_writes=0, "
            "stack_arg_reads=0; this_loc/this_unused are metadata, not AbiKey "
            "fields (an equivalent zero-stack thiscall metadata form with the "
            "same single-ECX params shares this AbiId; 2-stack thiscall/"
            "stdcall differ); code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// Probe-only CFG facts: one plain ret at " + hex32(kRetEa) +
            "; jz at " + hex32(kJzEa) + " -> " + hex32(kRetEa) + "; jnz at " +
            hex32(kJnzEa) + " -> " + hex32(kLoopEa) +
            "; loop body inc/shr; no EBP/ESP/guest stack.\n";
    text += "// Generated body links no memory/core helper; no pin/SHA/"
            "manifest/asset validation is added (the generator only byte-checks "
            "this body and the six direct-call sites). Windows is not run "
            "here.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v2_real_bitlength_probe_gen; do not "
              "edit.\n";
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
    source += "// Generated by age_engine_v2_real_bitlength_probe_gen; do not "
              "edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"v2_bitlength_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

bool verify_fastcall_facts(const age::engine::codegen::AbiFacts& facts,
                           const char*& what) {
    using age::engine::codegen::AbiFactsScope;
    using age::engine::codegen::StackBaseModel;
    if (facts.scope != AbiFactsScope::V2FastcallLeaf) {
        what = "facts scope is not V2FastcallLeaf";
        return false;
    }
    if (facts.entry_live_in !=
        age::engine::abi::RegSet::of(age::engine::abi::Reg::ECX)) {
        what = "facts entry_live_in is not exactly {ECX}";
        return false;
    }
    const age::engine::abi::RegSet expected_writes =
        age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX)
            .with(age::engine::abi::Reg::ECX);
    if (facts.exit_writes != expected_writes) {
        what = "facts exit_writes is not EAX+ECX";
        return false;
    }
    if (facts.flags_read != age::engine::codegen::kFlagZf ||
        facts.flags_written !=
            (age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf)) {
        what = "facts flags_read/flags_written is not ZF / CF+ZF";
        return false;
    }
    if (facts.frame_unknown ||
        facts.stack_base_model != StackBaseModel::NoStackAccess) {
        what = "facts frame is not the frameless NoStackAccess shape";
        return false;
    }
    if (!facts.stack_arg_reads.empty() || !facts.memory_reads.empty() ||
        !facts.memory_writes.empty() || !facts.saved_restored.empty() ||
        !facts.arg_address_taken.empty()) {
        what = "facts stack/memory/saved-restored/arg-address-taken facts are "
               "not empty";
        return false;
    }
    if (facts.normal_returns.size() != 1 ||
        facts.normal_returns[0].ea != kRetEa ||
        facts.normal_returns[0].ret_imm_bytes != 0 ||
        facts.normal_returns[0].tail_jump) {
        what = "facts normal_returns is not the single plain ret at +11";
        return false;
    }
    if (facts.cfg_blocks.size() != 3 ||
        facts.cfg_blocks[0].begin != kTargetEa ||
        facts.cfg_blocks[0].end != kLoopEa ||
        facts.cfg_blocks[1].begin != kLoopEa ||
        facts.cfg_blocks[1].end != kRetEa ||
        facts.cfg_blocks[2].begin != kRetEa ||
        facts.cfg_blocks[2].end != kRetEa + 1u) {
        what = "facts cfg_blocks is not the three expected blocks";
        return false;
    }
    if (facts.branches.size() != 2 ||
        facts.branches[0].ea != kJzEa ||
        facts.branches[0].target != kRetEa ||
        !facts.branches[0].conditional ||
        facts.branches[0].condition != age::engine::codegen::Cond::E ||
        facts.branches[1].ea != kJnzEa ||
        facts.branches[1].target != kLoopEa ||
        !facts.branches[1].conditional ||
        facts.branches[1].condition != age::engine::codegen::Cond::Ne) {
        what = "facts branches are not the expected jz/jnz loop branches";
        return false;
    }
    return true;
}

bool verify_fastcall_abi(const age::engine::abi::GuestAbi& abi,
                         const char*& what) {
    using age::engine::abi::AbiClass;
    using age::engine::abi::ArgAreaMode;
    using age::engine::abi::CleanupOwner;
    using age::engine::abi::Location;
    using age::engine::abi::Reg;
    using age::engine::abi::RetKind;
    if (abi.arg_area_mode != ArgAreaMode::Direct) {
        what = "ABI ArgAreaMode is not Direct";
        return false;
    }
    const bool this_loc_absent = abi.this_loc.kind == Location::Kind::None;
    const bool this_loc_ecx_metadata =
        abi.this_loc.kind == Location::Kind::Reg &&
        abi.this_loc.reg == Reg::ECX &&
        abi.this_loc.reg_hi == Reg::NONE &&
        abi.this_loc.reg_width == 32 &&
        abi.this_loc.stack_off == 0 && abi.this_loc.size == 4;
    if (abi.this_unused || !(this_loc_absent || this_loc_ecx_metadata)) {
        what = "ABI is not this_unused=false with this_loc absent or "
               "informational Register ECX";
        return false;
    }
    if (abi.params_count != 1 || abi.params.size() != 1) {
        what = "ABI params_count/params is not exactly one";
        return false;
    }
    const age::engine::abi::GuestParam& param = abi.params[0];
    if (param.index != 0 || param.cls != AbiClass::I32 || param.size != 4 ||
        param.is_this || param.loc.kind != Location::Kind::Reg ||
        param.loc.reg != Reg::ECX || param.loc.reg_hi != Reg::NONE ||
        param.loc.reg_width != 32 || param.loc.stack_off != 0 ||
        param.loc.size != 4) {
        what = "ABI params[0] is not the single I32/size 4 Register ECX "
               "parameter (is_this=false)";
        return false;
    }
    if (abi.ret.kind != RetKind::I32 || abi.ret.value_cls != AbiClass::I32 ||
        abi.ret.regs != age::engine::abi::RegSet::of(Reg::EAX) ||
        abi.ret.width_bits != 32) {
        what = "ABI return is not I32/I32/{EAX}/32";
        return false;
    }
    if (abi.cleanup.owner != CleanupOwner::Caller ||
        abi.cleanup.ret_imm_bytes != 0 || !abi.cleanup.unique_ret ||
        abi.cleanup.normal_ret_count != 1) {
        what = "ABI cleanup is not Caller/0/unique/1";
        return false;
    }
    const age::engine::abi::RegSet expected_writes =
        age::engine::abi::RegSet::of(Reg::EAX).with(Reg::ECX);
    if (abi.writes != expected_writes) {
        what = "ABI writes is not EAX+ECX";
        return false;
    }
    return true;
}

age::engine::abi::GuestAbi make_stdcall_guard_abi(
    const age::engine::abi::GuestAbi& base) {
    using age::engine::abi::AbiClass;
    using age::engine::abi::CleanupOwner;
    using age::engine::abi::Location;
    using age::engine::abi::Reg;
    age::engine::abi::GuestAbi abi = base;
    abi.id = age::engine::abi::kUnknownAbi;
    abi.params_count = 2;
    abi.params.clear();
    abi.params.reserve(2);
    for (u16 i = 0; i < 2; ++i) {
        age::engine::abi::GuestParam param;
        param.index = i;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        param.name_hint = nullptr;
        abi.params.push_back(param);
    }
    abi.this_loc = Location{};
    abi.this_unused = true;
    abi.cleanup.owner = CleanupOwner::Callee;
    abi.cleanup.ret_imm_bytes = 8;
    return abi;
}

age::engine::abi::GuestAbi make_two_stack_thiscall_guard_abi(
    const age::engine::abi::GuestAbi& base) {
    using age::engine::abi::AbiClass;
    using age::engine::abi::Location;
    using age::engine::abi::Reg;
    age::engine::abi::GuestAbi abi = make_stdcall_guard_abi(base);
    abi.this_unused = false;
    abi.this_loc.kind = Location::Kind::Reg;
    abi.this_loc.reg = Reg::ECX;
    abi.this_loc.reg_hi = Reg::NONE;
    abi.this_loc.reg_width = 32;
    abi.this_loc.stack_off = 0;
    abi.this_loc.size = 4;
    age::engine::abi::GuestParam this_param;
    this_param.index = 0;
    this_param.cls = AbiClass::I32;
    this_param.size = 4;
    this_param.loc.kind = Location::Kind::Reg;
    this_param.loc.reg = Reg::ECX;
    this_param.loc.reg_hi = Reg::NONE;
    this_param.loc.reg_width = 32;
    this_param.loc.stack_off = 0;
    this_param.loc.size = 4;
    this_param.is_this = true;
    abi.params_count = 3;
    abi.params.insert(abi.params.begin(), this_param);
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        abi.params[i].index = static_cast<u16>(i);
    }
    return abi;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: age_engine_v2_real_bitlength_probe_gen "
                     "<asset-path> <output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v2_bitlength.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }
    std::printf(
        "v2 real bitlength probe generator: loaded real AGE asset SHA-256 %s\n",
        image.sha256.c_str());

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(target_rva);
    if (section == nullptr || !section->executable()) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.target_section",
            "target EA is not in an executable section", kTargetEa));
    }
    const u64 delta = static_cast<u64>(target_rva) - section->va;
    const u64 available =
        std::min<u64>(static_cast<u64>(section->vsize) - delta,
                      static_cast<u64>(section->raw_size) - delta);
    if (delta >= section->vsize || delta >= section->raw_size ||
        available < kTargetLength) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.target_range",
            "target body of " + std::to_string(kTargetLength) +
                " bytes is not within the executable section's raw bytes",
            kTargetEa));
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(target_rva, &file_offset) ||
        static_cast<u64>(file_offset) + kTargetLength > image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.target_offset",
            "rva_to_file_offset failed for the target body", kTargetEa));
    }
    const std::span<const u8> body(image.bytes.data() + file_offset,
                                   kTargetLength);
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v2_bitlength.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    std::printf(
        "v2 real bitlength probe generator: target EA %s RVA %s body[%u]=%s\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength), hex_bytes(body).c_str());

    for (const guest_ea call_ea : kDirectCallEas) {
        if (!verify_direct_call(image, call_ea, kTargetEa, &error)) {
            return report_failure(make_diagnostic(
                "input", "v2_bitlength.direct_call_evidence", error, kTargetEa));
        }
        std::printf(
            "v2 real bitlength probe generator: direct call evidence at "
            ".text %s -> %s (seed/identity only)\n",
            hex32(call_ea).c_str(), hex32(kTargetEa).c_str());
    }

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_v2_fastcall_facts(
            body, kTargetEa, kTargetEa, &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }
    const char* facts_failure = nullptr;
    if (!verify_fastcall_facts(facts, facts_failure)) {
        return report_failure(make_diagnostic(
            "analyze", "v2_bitlength.facts_shape",
            std::string(facts_failure) + " (target 0x4e4810)", kTargetEa));
    }
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_v2_fastcall_abi_from_facts(
            facts, kTargetEa, &inferred_abi, &diagnostic)) {
        return report_failure(diagnostic);
    }
    const char* abi_failure = nullptr;
    if (!verify_fastcall_abi(inferred_abi, abi_failure)) {
        return report_failure(make_diagnostic(
            "analyze", "v2_bitlength.abi_shape",
            std::string(abi_failure) + " (target 0x4e4810)", kTargetEa));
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
            "input", "v2_bitlength.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v2_bitlength.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* fast_entry =
        table.find_by_ea(kTargetEa);
    if (fast_entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_bitlength.find_entry",
            "FunctionTable::find_by_ea missed the inserted fastcall entry",
            kTargetEa));
    }
    const age::engine::AbiId fastcall_abi_id = fast_entry->abi_id;

    // AbiId guards: the unified single-ECX shape is shared by a 0-stack
    // thiscall-equivalent metadata form (allowed same AbiId). A 2-stack
    // thiscall (0x4D49E0 representative) and a 2-stack stdcall (0x4D1820
    // representative) must remain different. The dummy entries are probe-only
    // test data for these guards.
    constexpr guest_ea kEquivDummyEa = 0x70000000u;
    constexpr guest_ea kTwoStackThiscallDummyEa = 0x70001000u;
    constexpr guest_ea kStdcallDummyEa = 0x70002000u;
    constexpr u32 kGuardDummyModule = 65535u;
    auto insert_guard = [&](guest_ea dummy_ea,
                            const age::engine::abi::GuestAbi& abi,
                            const char* label) -> bool {
        ModuleFnDesc guard_root{};
        guard_root.ea = dummy_ea;
        guard_root.module_id = kGuardDummyModule;
        guard_root.root_kind = age::engine::RootKind::OtherAddressTaken;
        guard_root.export_name = nullptr;
        guard_root.ordinal = 0;
        guard_root.has_ordinal = false;
        guard_root.owner = kProbeRootOwner;
        guard_root.rva = 0u;
        const age::engine::abi::CodeRange guard_range{
            dummy_ea, static_cast<guest_ea>(dummy_ea + kTargetLength),
            kGuardDummyModule, age::engine::abi::RangeRole::NormalBody};
        if (!table.insert(guard_root, abi, guard_range, &error)) {
            print_diagnostic(make_diagnostic(
                "plan", "v2_bitlength.abikey_guard_insert",
                std::string("FunctionTable::insert rejected the ") + label +
                    " guard entry: " + error,
                kTargetEa));
            return false;
        }
        return true;
    };

    // The unified single-ECX shape uses is_this=false and this_unused=false.
    // Its zero-stack thiscall-equivalent metadata form keeps the same params
    // and only sets informational this_loc Register ECX; this_loc/this_unused
    // are not AbiKey fields, so it must share the AbiId.
    age::engine::abi::GuestAbi zero_stack_thiscall_equiv_abi = inferred_abi;
    zero_stack_thiscall_equiv_abi.id = age::engine::abi::kUnknownAbi;
    zero_stack_thiscall_equiv_abi.this_loc.kind =
        age::engine::abi::Location::Kind::Reg;
    zero_stack_thiscall_equiv_abi.this_loc.reg = age::engine::abi::Reg::ECX;
    zero_stack_thiscall_equiv_abi.this_loc.reg_hi =
        age::engine::abi::Reg::NONE;
    zero_stack_thiscall_equiv_abi.this_loc.reg_width = 32;
    zero_stack_thiscall_equiv_abi.this_loc.stack_off = 0;
    zero_stack_thiscall_equiv_abi.this_loc.size = 4;
    zero_stack_thiscall_equiv_abi.this_unused = false;
    if (!insert_guard(kEquivDummyEa, zero_stack_thiscall_equiv_abi,
                      "0-stack thiscall-equivalent (single-ECX) shape")) {
        return 1;
    }
    age::engine::abi::GuestAbi two_stack_thiscall_abi =
        make_two_stack_thiscall_guard_abi(inferred_abi);
    if (!insert_guard(kTwoStackThiscallDummyEa, two_stack_thiscall_abi,
                      "2-stack thiscall shape")) {
        return 1;
    }
    age::engine::abi::GuestAbi stdcall_abi =
        make_stdcall_guard_abi(inferred_abi);
    if (!insert_guard(kStdcallDummyEa, stdcall_abi,
                      "2-stack stdcall shape")) {
        return 1;
    }
    const age::engine::abi::FunctionEntry* equiv_entry =
        table.find_by_ea(kEquivDummyEa);
    const age::engine::abi::FunctionEntry* two_stack_this_entry =
        table.find_by_ea(kTwoStackThiscallDummyEa);
    const age::engine::abi::FunctionEntry* stdcall_entry =
        table.find_by_ea(kStdcallDummyEa);
    if (equiv_entry == nullptr || two_stack_this_entry == nullptr ||
        stdcall_entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_bitlength.abikey_guard_find",
            "FunctionTable::find_by_ea missed a guard entry", kTargetEa));
    }
    if (fastcall_abi_id == age::engine::abi::kUnknownAbi ||
        equiv_entry->abi_id != fastcall_abi_id) {
        return report_failure(make_diagnostic(
            "plan", "v2_bitlength.abikey_guard_equiv",
            "the 0-stack thiscall-equivalent single-ECX shape did not share "
            "the fastcall AbiId (allowed same under the user ruling)",
            kTargetEa));
    }
    if (two_stack_this_entry->abi_id == age::engine::abi::kUnknownAbi ||
        stdcall_entry->abi_id == age::engine::abi::kUnknownAbi ||
        fastcall_abi_id == two_stack_this_entry->abi_id ||
        fastcall_abi_id == stdcall_entry->abi_id ||
        two_stack_this_entry->abi_id == stdcall_entry->abi_id) {
        return report_failure(make_diagnostic(
            "plan", "v2_bitlength.abikey_guard",
            "single-ECX, 2-stack thiscall and 2-stack stdcall shapes "
            "unexpectedly shared an AbiId",
            kTargetEa));
    }
    std::printf(
        "v2 real bitlength probe generator: AbiId guard single-ECX AbiId=%u; "
        "0-stack thiscall-equivalent AbiId=%u (same, allowed); 2-stack "
        "thiscall AbiId=%u; 2-stack stdcall AbiId=%u (2-stack shapes differ "
        "from single-ECX and from each other)\n",
        static_cast<unsigned>(fastcall_abi_id),
        static_cast<unsigned>(equiv_entry->abi_id),
        static_cast<unsigned>(two_stack_this_entry->abi_id),
        static_cast<unsigned>(stdcall_entry->abi_id));

    const age::engine::abi::FunctionEntry* entry =
        table.find_by_ea(kTargetEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v2_bitlength.find_entry_after_guard",
            "FunctionTable::find_by_ea lost the fastcall entry after the "
            "guard insert",
            kTargetEa));
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_v2_fastcall_function(
            *entry, body, kTargetEa, &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v2_bitlength.emit_empty",
            "generate_v2_fastcall_function returned an empty snippet",
            kTargetEa));
    }
    const std::string expected_declaration =
        "u32 lift_fn_1_004e4810(std::uint8_t* base, u32 a0);";
    if (result.declaration != expected_declaration) {
        return report_failure(make_diagnostic(
            "emit", "v2_bitlength.signature",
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
    if (!write_if_changed(output_dir / "v2_bitlength_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v2_bitlength_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v2 real bitlength probe generator: generated "
        "v2_bitlength_leaf.h/v2_bitlength_leaf.cpp (real AGE bytes; "
        "sha256=%s; selected_ea=%s; body_length=%u; module=%u; owner=%u; "
        "root_kind=OtherAddressTaken is a probe-only PLACEHOLDER (direct call "
        "evidence .text:0x4E3054/0x4E3287/0x4E5E24/0x4E5E47/0x4E623E/0x4E6256 "
        "verified, but not a final root "
        "and not product discovery); ECX is the single Register ECX parameter "
        "of the probe-only single-ECX equivalence class (single-argument "
        "fastcall and zero-stack thiscall are not distinguished; is_this=false, "
        "this_unused=false, canonical this_loc absent; no general fastcall "
        "classification; corpus 0x4DCD50 two-register case not implemented); "
        "params_count=1 (I32/size 4 Register ECX); ret=I32/EAX (bit-length); "
        "cleanup=Caller/0 "
        "(plain ret, no guest stack); writes=EAX+ECX; flags=ZF read/CF+ZF "
        "written; frameless NoStackAccess; FnId=%u; AbiId=%u; symbol=%s; "
        "qualified_symbol=%s; code_range=[%s,%s); base-first host ABI; base "
        "unused (no memory); no g_base/helper call/guest stack; no 07 fault "
        "bridge)\n",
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
