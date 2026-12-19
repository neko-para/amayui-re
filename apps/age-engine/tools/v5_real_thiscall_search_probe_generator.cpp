// P5 real-AGE thiscall string-search probe-only generation pipeline.
//
// Target (parent-selected): real AGE function 0x00476970, `int __thiscall
// sub_476970(_DWORD *this, const char *a2)" from the PE listing. It is NOT an
// Entry/Export. The body is read from the real PE and byte-checked:
//   [0x476970, 0x4769E5) = 117 bytes; the two ret 4 sites are 0x4769D2 and
//   0x4769E2 (the final ret starts 0x72 = 114 bytes after entry, so the whole
//   body including that final 3-byte ret is 117 bytes).
// The body is a table search: for each of `this[1]` entries, compare a2 with
// the NUL-terminated string at `this[2] + entry->offset`, returning
// entry->value on a hit or -1 (0xFFFFFFFF) otherwise. It has two local dword
// slots ([ebp-8]/[ebp-4]), EBX/ESI/EDI callee-saved push/pop, 8-bit DL reads
// and compare/test, indexed memory [ecx+edi*8+4], CF/ZF/SF/OF conditions and
// two normal returns (both ret 4). No call, guest memory write, FP, SSE or EH.
//
// This generator uses the P5 shared body/ABI layer:
//   analyze_function (shared CFG + FunctionFacts)
//   -> shared AbiEvidence + make_shared_cfg_abi_policy
//   -> infer_guest_abi (shared algorithm; no per-target counts/offsets)
//   -> FunctionTable (probe root + AbiId guards)
//   -> lower_guest_abi (one host signature lowering)
//   -> CfgEmitter (shared CFG emission).
// It does NOT use a V4 scope/classifier/facts/inference/emitter or a
// capability profile. `ThisParameter` is interface evidence (the ECX this
// pointer comes from the method-table thunk seed at 0x4769F0), not a function
// EA/name/byte selector.
//
// Probe-only root seed: module id 1 / owner 1 and root_kind OtherAddressTaken
// are placeholders, not product function discovery or a final root
// classification. The thunk 0x4769F0 is independently byte-checked only as
// seed evidence. No address-taken fact is claimed.
//
// Usage: age_engine_v5_real_thiscall_search_probe_gen <asset-path> <output-dir>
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
#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/cfg_emitter.h"
#include "codegen/validator.h"
#include "loader/pe_image.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using age::engine::abi::HostSignature;
using age::engine::codegen::CfgEmitter;
using age::engine::codegen::CfgEmitterConfig;
using age::engine::codegen::CfgEmitError;
using age::engine::codegen::CfgLocalSlot;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::Gpr32;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::out::CommentLine;

constexpr u32 kAgeImageBase = 0x400000u;
constexpr guest_ea kTargetEa = 0x00476970u;
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;
constexpr u32 kTargetLength = 0x75u;
constexpr u32 kSecondRetOffset = 0x72u;
constexpr std::array<u8, kTargetLength> kExpectedBody = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x53, 0x8B, 0x59, 0x04, 0x56, 0x57,
    0x33, 0xFF, 0x85, 0xDB, 0x7E, 0x47, 0x8B, 0x71, 0x18, 0x8B, 0x41, 0x08,
    0x89, 0x75, 0xF8, 0x89, 0x45, 0xFC, 0x8B, 0xFF, 0x8B, 0x06, 0x03, 0x45,
    0xFC, 0x8B, 0x4D, 0x08, 0x8A, 0x11, 0x3A, 0x10, 0x75, 0x1A, 0x84, 0xD2,
    0x74, 0x12, 0x8A, 0x51, 0x01, 0x3A, 0x50, 0x01, 0x75, 0x0E, 0x83, 0xC1,
    0x02, 0x83, 0xC0, 0x02, 0x84, 0xD2, 0x75, 0xE4, 0x33, 0xC0, 0xEB, 0x05,
    0x1B, 0xC0, 0x83, 0xD8, 0xFF, 0x85, 0xC0, 0x74, 0x14, 0x47, 0x83, 0xC6,
    0x08, 0x3B, 0xFB, 0x7C, 0xC7, 0x5F, 0x5E, 0x83, 0xC8, 0xFF, 0x5B, 0x8B,
    0xE5, 0x5D, 0xC2, 0x04, 0x00, 0x8B, 0x4D, 0xF8, 0x8B, 0x44, 0xF9, 0x04,
    0x5F, 0x5E, 0x5B, 0x8B, 0xE5, 0x5D, 0xC2, 0x04, 0x00,
};

// Thunk seed 0x4769F0: push ebp; mov ebp,esp; mov eax,[0x55E1BC];
// mov ecx,[eax+0x5D880]; mov ecx,[eax+ecx*4+0x7915C]; pop ebp;
// jmp 0x476970. Only seed/identity evidence.
constexpr guest_ea kThunkEa = 0x004769F0u;
constexpr u32 kThunkLength = 0x1Bu;
constexpr std::array<u8, kThunkLength> kExpectedThunk = {
    0x55, 0x8B, 0xEC, 0xA1, 0xBC, 0xE1, 0x55, 0x00, 0x8B, 0x88,
    0x80, 0xD8, 0x05, 0x00, 0x8B, 0x8C, 0x88, 0x5C, 0x91, 0x07,
    0x00, 0x5D, 0xE9, 0x65, 0xFF, 0xFF, 0xFF,
};

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v5_thiscall_search";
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
    std::fprintf(stderr, "v5 real thiscall search probe generator: %s\n",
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

bool read_target_bytes(const age::engine::loader::PeImage& image,
                       guest_ea ea, u32 length, std::span<const u8>* out,
                       std::string* failure) {
    if (ea < image.image_base) {
        *failure = "EA " + hex32(ea) + " is below the image base";
        return false;
    }
    const u32 rva = ea - image.image_base;
    const age::engine::loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        *failure = "EA " + hex32(ea) + " is not in an executable section";
        return false;
    }
    u32 offset = 0;
    if (!image.rva_to_file_offset(rva, &offset) ||
        static_cast<u64>(offset) + length > image.bytes.size()) {
        *failure = "EA " + hex32(ea) + " cannot be mapped to file bytes";
        return false;
    }
    *out = std::span<const u8>(image.bytes.data() + offset, length);
    return true;
}

bool verify_thunk(const age::engine::loader::PeImage& image,
                  std::string* failure) {
    std::span<const u8> bytes;
    if (!read_target_bytes(image, kThunkEa, kThunkLength, &bytes, failure)) {
        return false;
    }
    if (!std::equal(bytes.begin(), bytes.end(), kExpectedThunk.begin(),
                    kExpectedThunk.end())) {
        *failure = "thunk 0x4769F0 differs from the expected seed bytes: actual [" +
                   hex_bytes(bytes) + "]";
        return false;
    }
    const std::size_t jmp_offset = 0x16u;
    if (bytes[jmp_offset] != 0xE9) {
        *failure = "thunk seed does not end in a direct jmp";
        return false;
    }
    const u32 rel = static_cast<u32>(bytes[jmp_offset + 1]) |
                    (static_cast<u32>(bytes[jmp_offset + 2]) << 8) |
                    (static_cast<u32>(bytes[jmp_offset + 3]) << 16) |
                    (static_cast<u32>(bytes[jmp_offset + 4]) << 24);
    const guest_ea target = static_cast<guest_ea>(
        kThunkEa + jmp_offset + 5u + rel);
    if (target != kTargetEa) {
        *failure = "thunk jmp target " + hex32(target) + " is not " +
                   hex32(kTargetEa);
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
    text += "// Semantics: for each of this[1] entries compare a2 with the "
            "NUL-terminated string at this[2] + entry->offset; return the "
            "matching entry->value or -1 (0xFFFFFFFF). Guest this is ECX; one "
            "I32 stack argument; two ret 4 sites at 0x4769D2/0x4769E2 (the "
            "final ret 4 starts 0x72 = 114 bytes after entry, so the body is "
            "117 bytes including that ret).\n";
    text += "// P5 shared body semantics: standard EBP frame, two host-local "
            "dword slots at [ebp-8]/[ebp-4], EBX/ESI/EDI callee-saved push/pop "
            "(no host register state; saved values are function-local u32s), "
            "8-bit DL reads that preserve the parent EDX high 24 bits, 8-bit "
            "cmp/test CF/ZF/SF/OF, indexed memory [ecx+edi*8+4] with 32-bit "
            "wrapping EA, loops and two returns. General guest reads lower to "
            "age::engine::mem::rd8/rd32(base, ea); locals are host locals and "
            "never guest stack accesses. No call, guest memory write, FP/SSE/"
            "MMX or EH.\n";
    text += "// Probe-only root seed: module id " +
            std::to_string(entry.module) + ", owner " +
            std::to_string(entry.root_owner) + ", rva " + hex32(entry.rva) +
            ", root_kind OtherAddressTaken is a probe-only placeholder. Thunk "
            "0x4769F0 is byte-checked only as seed evidence; this is NOT a "
            "final root classification and NOT product function discovery.\n";
    text += "// ABI (AbiId " + std::to_string(entry.abi_id) +
            " from FunctionTable): this+1 stack; params_count=2 with params[0] "
            "ECX this (is_this=true), params[1] I32 Stack(0); this_loc=Register "
            "ECX, this_unused=false; Direct; Return I32/{EAX} width_bits=32; "
            "Cleanup Callee/ret_imm 4/normal_ret_count 2/unique_ret; writes "
            "EAX+ECX+EDX (saved/restored EBX/ESI/EDI excluded). Host signature "
            "is base-first: u32 lift_fn_1_00476970(std::uint8_t* base, u32 "
            "this_ptr, u32 a0); ret_imm is guest ABI metadata only and emits "
            "no guest stack cleanup (there is no 05 stack). Code range [" +
            hex32(range.begin) + ", " + hex32(range.end) + ").\n";
    text += "// Memory lowering: age::engine::mem::rd8/rd32 from "
            "core/mem_helper.h (probe-only unchecked helpers; no page-state/"
            "protection check, no fault bridge; module 07 is not wired yet). "
            "The host caches the 04 Arena mutable base locally and passes it "
            "as the first argument; no global base, no host pointer in the "
            "guest value domain. Windows is not run here.\n";
    return text;
}

std::string make_header(const age::engine::loader::PeImage& image,
                        const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range, u32 length,
                        const LeafCodegenResult& result) {
    std::string header;
    header +=
        "// Generated by age_engine_v5_real_thiscall_search_probe_gen; do not "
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
                        const LeafCodegenResult& result) {
    std::string source;
    source +=
        "// Generated by age_engine_v5_real_thiscall_search_probe_gen; do not "
        "edit.\n";
    source += make_input_comment(image, entry, range, length);
    source += "\n";
    source += "#include \"core/mem_helper.h\"\n";
    source += "#include \"v5_thiscall_search_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

bool verify_facts(const age::engine::codegen::FunctionFacts& facts,
                  const char*& what) {
    using namespace age::engine;
    using namespace age::engine::codegen;
    if (!facts.direct_calls.empty()) {
        // 03-S2a: direct-call FunctionFacts carry the fixed I32/EAX call-result
        // assumption, which this probe's ABI shape does not verify. Its pinned
        // body has no calls; reject loudly if that ever changes.
        what = "direct_calls is non-empty; the v5 thiscall ABI shape does not "
               "cover calls";
        return false;
    }
    const age::engine::abi::RegSet expected_live =
        age::engine::abi::RegSet::of(age::engine::abi::Reg::ECX);
    if (facts.entry_live_in != expected_live) {
        what = "entry_live_in is not exactly {ECX}";
        return false;
    }
    if (facts.exit_writes !=
        age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX).with(age::engine::abi::Reg::ECX).with(age::engine::abi::Reg::EDX)) {
        what = "exit_writes is not EAX+ECX+EDX (saved/restored EBX/ESI/EDI "
               "must be excluded)";
        return false;
    }
    if (facts.return_defs != age::engine::abi::RegSet::of(age::engine::abi::Reg::EAX)) {
        what = "return_defs is not exactly {EAX}";
        return false;
    }
    if (facts.frame_unknown ||
        facts.stack_base_model != age::engine::codegen::StackBaseModel::EbpFrame) {
        what = "facts frame is not the analyzed standard EbpFrame";
        return false;
    }
    if (facts.stack_arg_reads.size() != 1 ||
        !facts.stack_arg_reads[0].ebp_relative ||
        facts.stack_arg_reads[0].ebp_disp != 8 ||
        facts.stack_arg_reads[0].width_bits != 32 ||
        facts.stack_arg_reads[0].written_before_read) {
        what = "stack_arg_reads is not the single plain [ebp+8] read";
        return false;
    }
    if (facts.local_slots.size() != 2 ||
        facts.local_slots[0].ebp_disp != -8 ||
        facts.local_slots[0].width_bits != 32 ||
        facts.local_slots[1].ebp_disp != -4 ||
        facts.local_slots[1].width_bits != 32) {
        what = "local_slots is not the two dword slots [ebp-8]/[ebp-4]";
        return false;
    }
    if (facts.normal_returns.size() != 2 ||
        facts.normal_returns[0].ea != kTargetEa + 0x62u ||
        facts.normal_returns[0].ret_imm_bytes != 4 ||
        facts.normal_returns[0].tail_jump ||
        facts.normal_returns[1].ea != kTargetEa + kSecondRetOffset ||
        facts.normal_returns[1].ret_imm_bytes != 4 ||
        facts.normal_returns[1].tail_jump) {
        what = "normal_returns is not the two ret 4 sites 0x4769D2/0x4769E2";
        return false;
    }
    if (facts.saved_restored.size() != 3) {
        what = "saved_restored does not contain EBX/ESI/EDI";
        return false;
    }
    const age::engine::abi::Reg expected_saved[3] = {age::engine::abi::Reg::EBX, age::engine::abi::Reg::ESI, age::engine::abi::Reg::EDI};
    const guest_ea expected_save_ea[3] = {kTargetEa + 0x6u, kTargetEa + 0xAu,
                                          kTargetEa + 0xBu};
    for (std::size_t i = 0; i < 3; ++i) {
        if (facts.saved_restored[i].reg != expected_saved[i] ||
            facts.saved_restored[i].save_ea != expected_save_ea[i] ||
            facts.saved_restored[i].restore_eas.size() != 2) {
            what = "saved_restored is not the EBX/ESI/EDI push/pop pairs";
            return false;
        }
    }
    if (facts.memory_reads.size() != 9) {
        what = "memory_reads does not contain the nine general guest reads";
        return false;
    }
    struct ExpectedRead {
        guest_ea ea;
        age::engine::abi::Reg base;
        u8 width_bits;
        u32 disp;
        bool has_index;
        age::engine::abi::Reg index;
        u8 scale;
    };
    const std::array<ExpectedRead, 9> expected_reads{{
        {kTargetEa + 0x07u, age::engine::abi::Reg::ECX, 32, 4u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x12u, age::engine::abi::Reg::ECX, 32, 0x18u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x15u, age::engine::abi::Reg::ECX, 32, 8u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x20u, age::engine::abi::Reg::ESI, 32, 0u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x28u, age::engine::abi::Reg::ECX, 8, 0u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x2Au, age::engine::abi::Reg::EAX, 8, 0u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x32u, age::engine::abi::Reg::ECX, 8, 1u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x35u, age::engine::abi::Reg::EAX, 8, 1u, false, age::engine::abi::Reg::NONE, 1},
        {kTargetEa + 0x68u, age::engine::abi::Reg::ECX, 32, 4u, true, age::engine::abi::Reg::EDI, 8},
    }};
    for (std::size_t i = 0; i < expected_reads.size(); ++i) {
        const age::engine::codegen::MemoryRead& actual = facts.memory_reads[i];
        const ExpectedRead& expected = expected_reads[i];
        if (actual.ea != expected.ea || actual.base != expected.base ||
            actual.width_bits != expected.width_bits ||
            actual.disp != expected.disp ||
            actual.has_index != expected.has_index ||
            actual.index != expected.index || actual.scale != expected.scale) {
            what = "memory_reads is not the expected base/index/scale/disp "
                   "sequence";
            return false;
        }
    }
    if (facts.flags_read !=
            (kFlagCf | kFlagZf | kFlagSf | kFlagOf) ||
        facts.flags_written !=
            (kFlagCf | kFlagZf | kFlagSf | kFlagOf)) {
        what = "flags_read/flags_written is not CF+ZF+SF+OF";
        return false;
    }
    if (facts.branches.size() != 8 || facts.cfg_blocks.empty()) {
        what = "branch/CFG facts are not the expected loop structure";
        return false;
    }
    return true;
}

bool verify_abi(const age::engine::abi::GuestAbi& abi, const char*& what) {
    using namespace age::engine::abi;
    if (abi.arg_area_mode != ArgAreaMode::Direct || abi.this_unused ||
        abi.this_loc.kind != Location::Kind::Reg ||
        abi.this_loc.reg != Reg::ECX || abi.this_loc.reg_width != 32 ||
        abi.this_loc.size != 4) {
        what = "ABI this metadata is not ECX this (this_unused=false)";
        return false;
    }
    if (abi.params_count != 2 || abi.params.size() != 2 ||
        !abi.params[0].is_this || abi.params[0].index != 0 ||
        abi.params[0].cls != AbiClass::I32 || abi.params[0].size != 4 ||
        abi.params[0].loc.kind != Location::Kind::Reg ||
        abi.params[0].loc.reg != Reg::ECX ||
        abi.params[0].loc.reg_width != 32 ||
        abi.params[0].loc.size != 4 || abi.params[1].is_this ||
        abi.params[1].index != 1 || abi.params[1].cls != AbiClass::I32 ||
        abi.params[1].size != 4 ||
        abi.params[1].loc.kind != Location::Kind::Stack ||
        abi.params[1].loc.stack_off != 0 ||
        abi.params[1].loc.size != 4) {
        what = "ABI params are not this ECX + one I32 Stack(0)";
        return false;
    }
    if (abi.ret.kind != RetKind::I32 || abi.ret.value_cls != AbiClass::I32 ||
        abi.ret.regs != RegSet::of(Reg::EAX) || abi.ret.width_bits != 32) {
        what = "ABI return is not I32/{EAX}/32";
        return false;
    }
    if (abi.cleanup.owner != CleanupOwner::Callee ||
        abi.cleanup.ret_imm_bytes != 4 || !abi.cleanup.unique_ret ||
        abi.cleanup.normal_ret_count != 2) {
        what = "ABI cleanup is not Callee/ret_imm 4/unique/two returns";
        return false;
    }
    if (abi.writes != RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX)) {
        what = "ABI writes is not EAX+ECX+EDX";
        return false;
    }
    return true;
}

age::engine::abi::GuestAbi make_guard_abi(
    const age::engine::abi::GuestAbi& base, int shape) {
    using namespace age::engine::abi;
    GuestAbi abi = base;
    if (shape == 0) {
        // Two-stack thiscall shape (this ECX + Stack(0/4), Callee/8).
        GuestParam extra;
        extra.index = 2;
        extra.cls = AbiClass::I32;
        extra.size = 4;
        extra.loc.kind = Location::Kind::Stack;
        extra.loc.reg = Reg::NONE;
        extra.loc.stack_off = 4;
        extra.loc.size = 4;
        abi.params.push_back(extra);
        abi.params_count = 3;
        for (std::size_t i = 0; i < abi.params.size(); ++i) {
            abi.params[i].index = static_cast<age::engine::u16>(i);
        }
        abi.cleanup.owner = CleanupOwner::Callee;
        abi.cleanup.ret_imm_bytes = 8;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        abi.this_loc.reg_width = 32;
        abi.this_loc.size = 4;
        abi.this_unused = false;
    } else if (shape == 1) {
        // Two-stack stdcall shape (no this, two stack params, Callee/8).
        GuestParam first;
        first.index = 0;
        first.cls = AbiClass::I32;
        first.size = 4;
        first.loc.kind = Location::Kind::Stack;
        first.loc.reg = Reg::NONE;
        first.loc.stack_off = 0;
        first.loc.size = 4;
        GuestParam second = first;
        second.index = 1;
        second.loc.stack_off = 4;
        abi.params = {first, second};
        abi.params_count = 2;
        abi.this_loc = Location{};
        abi.this_unused = true;
        abi.cleanup.owner = CleanupOwner::Callee;
        abi.cleanup.ret_imm_bytes = 8;
    } else {
        // Single-ECX shape (one Register ECX param, no stack, Caller/0).
        GuestParam first;
        first.index = 0;
        first.cls = AbiClass::I32;
        first.size = 4;
        first.loc.kind = Location::Kind::Reg;
        first.loc.reg = Reg::ECX;
        first.loc.reg_width = 32;
        first.loc.size = 4;
        first.is_this = false;
        abi.params = {first};
        abi.params_count = 1;
        abi.this_loc = Location{};
        abi.this_unused = false;
        abi.cleanup.owner = CleanupOwner::Caller;
        abi.cleanup.ret_imm_bytes = 0;
    }
    return abi;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: age_engine_v5_real_thiscall_search_probe_gen "
                     "<asset-path> <output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);
    std::string error;

    age::engine::loader::PeImage image;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    if (image.image_base + image.entry_rva == kTargetEa) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.not_entry",
            "target EA is the PE entry; the probe only accepts a non-Entry "
            "function",
            kTargetEa));
    }
    for (const age::engine::loader::ExportDesc& export_desc : image.exports) {
        if (image.image_base + export_desc.rva == kTargetEa) {
            return report_failure(make_diagnostic(
                "input", "v5_thiscall.not_export",
                "target EA is an Export; the probe only accepts a non-Export "
                "function",
                kTargetEa));
        }
    }

    if (kTargetEa < image.image_base) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.target_rva",
            "target EA is below the image base", kTargetEa));
    }
    const u32 target_rva = kTargetEa - image.image_base;
    std::span<const u8> body;
    if (!read_target_bytes(image, kTargetEa, kTargetLength, &body, &error)) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.target_bytes", error, kTargetEa));
    }
    if (!std::equal(body.begin(), body.end(), kExpectedBody.begin(),
                    kExpectedBody.end())) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.body_mismatch",
            "actual target body differs from the expected probe body: expected [" +
                hex_bytes(std::span<const u8>(kExpectedBody.data(),
                                              kExpectedBody.size())) +
                "] actual [" + hex_bytes(body) + "]",
            kTargetEa));
    }
    if (!verify_thunk(image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v5_thiscall.thunk_seed", error, kTargetEa));
    }
    std::printf(
        "v5 real thiscall search probe generator: loaded real AGE asset SHA-256 "
        "%s\n",
        image.sha256.c_str());
    std::printf(
        "v5 real thiscall search probe generator: target EA %s RVA %s "
        "body_length=%u (final ret 4 at +%u = 0x%08x, so +0x72 is 114 bytes and "
        "the complete body is 117 bytes); thunk %s verified as seed evidence\n",
        hex32(kTargetEa).c_str(), hex32(target_rva).c_str(),
        static_cast<unsigned>(kTargetLength),
        static_cast<unsigned>(kSecondRetOffset),
        static_cast<unsigned>(kTargetEa + kSecondRetOffset),
        hex32(kThunkEa).c_str());

    Diagnostic diagnostic;
    FunctionAnalysis analysis;
    if (!age::engine::codegen::analyze_function(body, kTargetEa, &analysis,
                                                &diagnostic)) {
        return report_failure(diagnostic);
    }
    const char* facts_failure = nullptr;
    if (!verify_facts(analysis.facts, facts_failure)) {
        return report_failure(make_diagnostic(
            "analyze", "v5_thiscall.facts_shape",
            std::string(facts_failure) + " (target 0x476970)", kTargetEa));
    }

    age::engine::abi::AbiEvidence evidence;
    evidence.stack_base_model = analysis.facts.stack_base_model;
    evidence.frame_known = !analysis.facts.frame_unknown;
    evidence.entry_live_in = analysis.facts.entry_live_in;
    evidence.exit_writes = analysis.facts.exit_writes;
    evidence.normal_returns = analysis.facts.normal_returns;
    evidence.stack_arg_reads = analysis.facts.stack_arg_reads;
    evidence.arg_address_taken = analysis.facts.arg_address_taken;
    evidence.saved_restored = analysis.facts.saved_restored;
    evidence.memory_reads = analysis.facts.memory_reads;
    evidence.memory_writes = analysis.facts.memory_writes;
    evidence.flags_read = analysis.facts.flags_read;

    const age::engine::abi::AbiInferencePolicy policy =
        age::engine::abi::make_shared_cfg_abi_policy(
            age::engine::abi::EcxRole::ThisParameter);
    age::engine::abi::GuestAbi inferred_abi;
    age::engine::abi::AbiInferenceError abi_error;
    if (!age::engine::abi::infer_guest_abi(evidence, policy, &inferred_abi,
                                           &abi_error)) {
        return report_failure(make_diagnostic(
            "analyze", "gen.abi_missing",
            "shared ABI inference rejected the target evidence: form=" +
                abi_error.form + " reason=" + abi_error.reason,
            kTargetEa));
    }
    const char* abi_failure = nullptr;
    if (!verify_abi(inferred_abi, abi_failure)) {
        return report_failure(make_diagnostic(
            "analyze", "v5_thiscall.abi_shape", abi_failure, kTargetEa));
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
            "input", "v5_thiscall.root_identity",
            "probe root identity mismatch: image_base " +
                hex32(image.image_base) + " + rva " + hex32(root.rva) +
                " != ea " + hex32(root.ea),
            kTargetEa));
    }

    age::engine::abi::FunctionTable table;
    if (!table.insert(root, inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v5_thiscall.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kTargetEa));
    }
    const age::engine::abi::FunctionEntry* target_entry =
        table.find_by_ea(kTargetEa);
    if (target_entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v5_thiscall.find_entry",
            "FunctionTable::find_by_ea missed the inserted target entry",
            kTargetEa));
    }
    const age::engine::AbiId target_abi_id = target_entry->abi_id;

    struct GuardSpec {
        int shape;
        guest_ea ea;
        const char* name;
    };
    const std::array<GuardSpec, 3> guards{{
        {0, 0x70000010u, "2-stack thiscall"},
        {1, 0x70000020u, "2-stack stdcall"},
        {2, 0x70000030u, "single-ECX"},
    }};
    age::engine::AbiId guard_ids[3] = {age::engine::abi::kUnknownAbi,
                                       age::engine::abi::kUnknownAbi,
                                       age::engine::abi::kUnknownAbi};
    for (std::size_t i = 0; i < guards.size(); ++i) {
        const age::engine::abi::GuestAbi guard_abi =
            make_guard_abi(inferred_abi, guards[i].shape);
        ModuleFnDesc guard_root{};
        guard_root.ea = guards[i].ea;
        guard_root.module_id = 65535u;
        guard_root.root_kind = age::engine::RootKind::OtherAddressTaken;
        guard_root.export_name = nullptr;
        guard_root.ordinal = 0;
        guard_root.has_ordinal = false;
        guard_root.owner = kProbeRootOwner;
        guard_root.rva = 0u;
        const age::engine::abi::CodeRange guard_range{
            guards[i].ea, static_cast<guest_ea>(guards[i].ea + 1u), 65535u,
            age::engine::abi::RangeRole::NormalBody};
        if (!table.insert(guard_root, guard_abi, guard_range, &error)) {
            return report_failure(make_diagnostic(
                "plan", "v5_thiscall.abikey_guard_insert",
                std::string("FunctionTable::insert rejected the ") +
                    guards[i].name + " ABI guard entry: " + error,
                kTargetEa));
        }
        const age::engine::abi::FunctionEntry* guard_entry =
            table.find_by_ea(guards[i].ea);
        if (guard_entry == nullptr ||
            guard_entry->abi_id == age::engine::abi::kUnknownAbi) {
            return report_failure(make_diagnostic(
                "plan", "v5_thiscall.abikey_guard_missing",
                std::string("lookup missed the ") + guards[i].name +
                    " ABI guard entry",
                kTargetEa));
        }
        guard_ids[i] = guard_entry->abi_id;
        if (guard_ids[i] == target_abi_id) {
            return report_failure(make_diagnostic(
                "plan", "v5_thiscall.abikey_guard",
                std::string("the this+1-stack target and the ") +
                    guards[i].name + " guard unexpectedly shared an AbiId",
                kTargetEa));
        }
    }
    if (guard_ids[0] == guard_ids[1] || guard_ids[0] == guard_ids[2] ||
        guard_ids[1] == guard_ids[2]) {
        return report_failure(make_diagnostic(
            "plan", "v5_thiscall.abikey_guard_distinct",
            "the 2-stack thiscall, 2-stack stdcall and single-ECX guard "
            "shapes did not receive distinct AbiIds",
            kTargetEa));
    }
    std::printf(
        "v5 real thiscall search probe generator: AbiId target(this+1 stack)="
        "%u guards(2-stack thiscall=%u, 2-stack stdcall=%u, single-ECX=%u) "
        "distinct\n",
        static_cast<unsigned>(target_abi_id),
        static_cast<unsigned>(guard_ids[0]),
        static_cast<unsigned>(guard_ids[1]),
        static_cast<unsigned>(guard_ids[2]));

    target_entry = table.find_by_ea(kTargetEa);
    if (target_entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v5_thiscall.find_entry_after_guard",
            "FunctionTable::find_by_ea lost the target entry after the guard "
            "inserts",
            kTargetEa));
    }

    HostSignature host_signature;
    age::engine::abi::AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(
            inferred_abi, age::engine::abi::HostAbiContract{}, &host_signature,
            &lowering_error)) {
        return report_failure(make_diagnostic(
            "emit", "v5_thiscall.abi_lowering",
            "lower_guest_abi rejected the ABI: " + lowering_error.code + " " +
                lowering_error.form + " " + lowering_error.reason,
            kTargetEa));
    }
    if (host_signature.params.size() != 3 ||
        host_signature.params[0].origin !=
            age::engine::abi::HostParam::Origin::Base ||
        host_signature.params[0].name != "base" ||
        host_signature.params[1].origin !=
            age::engine::abi::HostParam::Origin::This ||
        host_signature.params[1].name != "this_ptr" ||
        host_signature.params[2].name != "a0" ||
        host_signature.ret != age::engine::abi::HostValueType::U32) {
        return report_failure(make_diagnostic(
            "emit", "v5_thiscall.host_signature",
            "host lowering did not produce base/this_ptr/a0 -> u32",
            kTargetEa));
    }

    const std::string fn_name = "lift_fn_" + std::to_string(target_entry->module) +
                                "_" + hex32(target_entry->ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string expected_signature =
        "u32 lift_fn_1_00476970(std::uint8_t* base, u32 this_ptr, u32 a0)";
    if (signature != expected_signature) {
        return report_failure(make_diagnostic(
            "emit", "v5_thiscall.signature",
            "host signature is '" + signature + "', expected '" +
                expected_signature + "'",
            kTargetEa));
    }

    const age::engine::codegen::CfgFlagsPlan flag_plan =
        age::engine::codegen::analyze_cfg_flags(analysis.cfg);
    if ((flag_plan.entry_live & age::engine::codegen::kCfgMaterializableFlags) !=
        0) {
        return report_failure(make_diagnostic(
            "emit", "v5_thiscall.entry_flags",
            "the generated CFG consumes a flag before any definition on "
            "entry",
            kTargetEa));
    }

    CfgEmitterConfig emitter_config;
    emitter_config.symbol = symbol;
    emitter_config.function_name = fn_name;
    emitter_config.header_comments = {
        CommentLine{"guest fn " + hex32(target_entry->ea) +
                    " (probe-only candidate function; shared P5 CFG body; "
                    "host params from the inferred ABI)"},
        CommentLine{"Guest GPRs have no host register state: "
                    "EAX/ECX/EDX/EBX/ESI/EDI are function-local u32s. ECX is "
                    "initialized from this_ptr; EBX/ESI/EDI push saves and "
                    "pop restores the local. Locals [ebp-8]/[ebp-4] are host "
                    "u32 locals, not guest stack accesses. DL writes preserve "
                    "the parent EDX high 24 bits. General guest reads lower to "
                    "age::engine::mem::rd8/rd32(base, ea) with the u32-wrapping "
                    "EA. Both ret 4 sites return r_eax; ret_imm 4 is guest ABI "
                    "metadata only."},
    };
    emitter_config.local_registers = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi),
    };
    for (const age::engine::codegen::SavedRestored& saved :
         analysis.facts.saved_restored) {
        if (saved.reg == age::engine::abi::Reg::EBX) {
            emitter_config.saved_slot_registers.push_back(
                static_cast<u8>(Gpr32::Ebx));
        } else if (saved.reg == age::engine::abi::Reg::ESI) {
            emitter_config.saved_slot_registers.push_back(
                static_cast<u8>(Gpr32::Esi));
        } else if (saved.reg == age::engine::abi::Reg::EDI) {
            emitter_config.saved_slot_registers.push_back(
                static_cast<u8>(Gpr32::Edi));
        }
    }
    for (const age::engine::codegen::LocalSlotFact& local :
         analysis.facts.local_slots) {
        CfgLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        emitter_config.local_slots.push_back(slot);
    }

    LeafCodegenResult result;
    CfgEmitter emitter(inferred_abi, host_signature, analysis.cfg, flag_plan,
                       std::move(emitter_config));
    CfgEmitError emit_error;
    if (!emitter.emit(&result, &emit_error)) {
        return report_failure(make_diagnostic(
            "emit", "v5_thiscall.emit",
            "CfgEmitter failed at EA " + hex32(emit_error.insn_ea) + " (kind=" +
                std::to_string(static_cast<unsigned>(emit_error.kind)) + ")",
            kTargetEa));
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v5_thiscall.emit_empty",
            "CfgEmitter returned an empty snippet", kTargetEa));
    }

    const std::string header =
        make_header(image, *target_entry, range, kTargetLength, result);
    const std::string source =
        make_source(image, *target_entry, range, kTargetLength, result);
    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        return report_io_failure("cannot create output directory '" +
                                 output_dir.string() + "': " + ec.message());
    }
    if (!write_if_changed(output_dir / "v5_thiscall_search_leaf.h", header,
                          &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v5_thiscall_search_leaf.cpp", source,
                          &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v5 real thiscall search probe generator: generated "
        "v5_thiscall_search_leaf.h/.cpp (selected_ea=%s; body_length=%u; "
        "module=%u; owner=%u; root_kind=OtherAddressTaken placeholder, "
        "thunk seed evidence, probe-only, NOT product function discovery/root "
        "classification; this+1 stack; params_count=2; ret=I32/EAX; "
        "cleanup=Callee/4 normal_ret_count=2; this_unused=false; "
        "writes=EAX+ECX+EDX; locals=-8/-4; memory_reads=%zu (indexed=1); "
        "flags_read=CF/ZF/SF/OF; saved_restored=EBX/ESI/EDI; FnId=%u; "
        "AbiId=%u; symbol=%s; qualified_symbol=%s; code_range=[%s,%s); "
        "returns=%zu; branches=%zu; cfg_blocks=%zu)\n",
        hex32(target_entry->ea).c_str(),
        static_cast<unsigned>(kTargetLength),
        static_cast<unsigned>(target_entry->module),
        static_cast<unsigned>(target_entry->root_owner),
        analysis.facts.memory_reads.size(),
        static_cast<unsigned>(target_entry->id),
        static_cast<unsigned>(target_entry->abi_id), symbol_short.c_str(),
        result.symbol.c_str(),
        hex32(range.begin).c_str(), hex32(range.end).c_str(),
        analysis.facts.normal_returns.size(),
        analysis.facts.branches.size(), analysis.facts.cfg_blocks.size());
    return 0;
}
