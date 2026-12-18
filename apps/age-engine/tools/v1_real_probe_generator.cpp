// Module 12 V1 real-AGE probe-only generation pipeline (design 12
// §3.1/§3.4.3, §5; plan §2.1/§2.3, §3 B1).
//
// This is a build-time executable, not a general generator and not product
// function discovery. It reads the real AGE PE32 x86 asset read-only and
// performs a probe-only address-taken candidate scan: each aligned 4-byte
// little-endian absolute value in a non-executable section's raw bytes that
// falls inside an executable section's virtual range becomes a candidate.
// Unaligned 4-byte windows are not scanned. Candidates are deduplicated and
// tried in ascending EA order. The lowest candidate that the
// existing V1 pipeline accepts as a straight-line leaf returning EAX=0 is
// selected:
//
//   03 decode/classify + analyze_leaf_facts (exact byte range ending in plain ret)
//   02 infer_leaf_abi_from_facts -> FunctionTable::insert / find_by_ea
//   03 generate_leaf_function
//
// "Returning EAX=0" is checked generically by evaluating the decoded V1
// instruction sequence over the 32-bit GPRs; no byte pattern, EA, or name is
// special-cased. This tool does not implement function discovery, root
// classification, pin/manifest/L1, CFG, complete ABI analysis, or runtime
// tables. It never uses the old emulator/AOT semantics. Module id and owner 1
// are probe-only fixture assignments for the AGE main module; no manifest or
// module-id allocation has been implemented.
//
// Usage: age_engine_v1_real_probe_gen <asset-path> <output-dir>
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
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/abi_facts.h"
#include "codegen/classify.h"
#include "codegen/decode.h"
#include "codegen/leaf_codegen.h"
#include "codegen/ir.h"
#include "loader/pe_image.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u64;
using age::engine::u32;
using age::engine::u8;

// Parent-fixed real-AGE probe fixture identity (design 01 §3.2, A4).
constexpr u32 kAgeImageBase = 0x400000u;
// Probe-only AGE main-module assignment. Not a final manifest/module-id result:
// 01 manifest and module-id allocation are not implemented in this slice.
constexpr u32 kProbeModuleId = 1u;
constexpr u32 kProbeRootOwner = 1u;

// ---- diagnostics ----------------------------------------------------------

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v1_real_probe";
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
    std::fprintf(stderr, "v1 real probe generator: %s\n", reason.c_str());
    return 2;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(value));
    return buffer;
}

std::string unqualified_symbol(const std::string& symbol) {
    const std::size_t pos = symbol.rfind("::");
    return pos == std::string::npos ? symbol : symbol.substr(pos + 2);
}

// ---- deterministic file output -------------------------------------------

// Binary write with fixed LF newlines, same convention as the synthetic V1
// generator: no timestamps, host paths, or random data; unchanged content keeps
// the existing mtime so an unchanged generation does not touch the file.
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

// ---- probe-only address-taken candidate scan -----------------------------

struct ExecRange {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive
};

std::vector<ExecRange> executable_ranges(const age::engine::loader::PeImage& image) {
    std::vector<ExecRange> ranges;
    for (const age::engine::loader::PeSection& section : image.sections) {
        if (!section.executable() || section.vsize == 0) {
            continue;
        }
        const guest_ea begin =
            static_cast<guest_ea>(image.image_base + section.va);
        const guest_ea end =
            static_cast<guest_ea>(static_cast<u64>(begin) + section.vsize);
        if (end > begin) {
            ranges.push_back({begin, end});
        }
    }
    return ranges;
}

u32 read_le32(const std::vector<u8>& bytes, std::size_t offset) {
    return static_cast<u32>(bytes[offset + 0]) |
           (static_cast<u32>(bytes[offset + 1]) << 8) |
           (static_cast<u32>(bytes[offset + 2]) << 16) |
           (static_cast<u32>(bytes[offset + 3]) << 24);
}

// Probe-only address-taken candidate scan (not product root/function discovery):
// read non-executable sections' raw-backed bytes as 4-byte aligned little-
// endian absolute values and keep those that land in any executable section's
// virtual range. Deduplicate and sort by EA.
std::vector<guest_ea> collect_address_taken_candidates(
    const age::engine::loader::PeImage& image, std::size_t* scanned_bytes) {
    const std::vector<ExecRange> ranges = executable_ranges(image);
    std::vector<guest_ea> candidates;
    std::size_t total = 0;
    for (const age::engine::loader::PeSection& section : image.sections) {
        if (section.executable() || section.raw_size == 0 || section.vsize == 0) {
            continue;
        }
        const u64 raw_span =
            std::min<u64>(section.raw_size, section.vsize);
        if (raw_span < 4) {
            continue;
        }
        if (static_cast<u64>(section.raw_offset) + raw_span >
            image.bytes.size()) {
            continue;
        }
        total += static_cast<std::size_t>(raw_span);
        // Only 4-byte aligned words are address-taken candidates.
        for (std::size_t i = 0; i + 4 <= raw_span; i += 4) {
            const guest_ea value = read_le32(
                image.bytes, static_cast<std::size_t>(section.raw_offset) + i);
            for (const ExecRange& range : ranges) {
                if (value >= range.begin && value < range.end) {
                    candidates.push_back(value);
                    break;
                }
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()),
                     candidates.end());
    if (scanned_bytes != nullptr) {
        *scanned_bytes = total;
    }
    return candidates;
}

// Find the exact byte length from `ea` to the first plain near ret along the
// linear decode. Any decode/classification failure, branch, or ret imm16 ends
// the attempt: the V1 leaf range must be straight-line and end in plain ret.
// The range bytes are still subject to analyze_leaf_facts/inference/codegen.
bool find_plain_ret_range(const age::engine::loader::PeImage& image,
                          guest_ea ea, u32* length) {
    if (ea < image.image_base) {
        return false;
    }
    const u32 rva = ea - image.image_base;
    const age::engine::loader::PeSection* section =
        image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    const u64 delta = static_cast<u64>(rva) - section->va;
    if (delta >= section->vsize || delta >= section->raw_size) {
        return false;
    }
    const u64 available = std::min<u64>(
        static_cast<u64>(section->vsize) - delta,
        static_cast<u64>(section->raw_size) - delta);
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(rva, &file_offset)) {
        return false;
    }
    if (static_cast<u64>(file_offset) + available > image.bytes.size()) {
        return false;
    }
    const std::span<const u8> bytes(image.bytes.data() + file_offset,
                                    static_cast<std::size_t>(available));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const age::engine::codegen::DecodeResult decoded =
            age::engine::codegen::decode_instruction(
                bytes.subspan(offset),
                ea + static_cast<guest_ea>(offset));
        if (!decoded.ok() || decoded.insn->length == 0 ||
            decoded.insn->length > bytes.size() - offset) {
            return false;
        }
        const age::engine::codegen::DecodedInsn& insn = *decoded.insn;
        if (insn.op == age::engine::codegen::Op::Jmp ||
            insn.op == age::engine::codegen::Op::Jcc ||
            insn.branch != age::engine::codegen::BranchKind::None) {
            return false;
        }
        const age::engine::codegen::ClassifyResult classified =
            age::engine::codegen::classify_v1(insn);
        if (!classified.ok()) {
            return false;
        }
        offset += insn.length;
        if (classified.facts->structure ==
            age::engine::codegen::StructuralKind::RetImm) {
            return false;
        }
        if (classified.facts->structure ==
            age::engine::codegen::StructuralKind::Ret) {
            *length = static_cast<u32>(offset);
            return true;
        }
    }
    return false;
}

// ---- V1 leaf semantics: EAX returns 0 ------------------------------------

// Generic evaluator for the accepted V1 straight-line value forms. It tracks
// exact 32-bit values in the eight GPRs; any value not provably known becomes
// unknown. The leaf is accepted only if the value in EAX at plain ret is
// provably exactly 0. Zeroing idioms xor r,r / sub r,r are value facts (they
// read neither operand), matching 03 Sb/leaf-codegen rules. No byte string or
// EA is special-cased.
bool eax_returns_zero(std::span<const u8> code, guest_ea code_base) {
    using age::engine::codegen::Gpr32;
    using age::engine::codegen::InsnRole;
    using age::engine::codegen::Op;
    using age::engine::codegen::Operand;
    using age::engine::codegen::OperandKind;
    using age::engine::codegen::RegClass;
    using age::engine::codegen::StructuralKind;

    std::array<std::optional<u32>, 8> regs;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const age::engine::codegen::DecodeResult decoded =
            age::engine::codegen::decode_instruction(
                code.subspan(offset),
                code_base + static_cast<guest_ea>(offset));
        if (!decoded.ok() || decoded.insn->length == 0 ||
            decoded.insn->length > code.size() - offset) {
            return false;
        }
        const age::engine::codegen::DecodedInsn& insn = *decoded.insn;
        const age::engine::codegen::ClassifyResult classified =
            age::engine::codegen::classify_v1(insn);
        if (!classified.ok()) {
            return false;
        }
        if (classified.facts->role == InsnRole::Structural) {
            switch (classified.facts->structure) {
                case StructuralKind::Ret: {
                    if (offset + insn.length != code.size()) {
                        return false;
                    }
                    const std::optional<u32>& eax =
                        regs[static_cast<u8>(Gpr32::Eax)];
                    return eax.has_value() && *eax == 0u;
                }
                case StructuralKind::RetImm:
                case StructuralKind::None:
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                    // The V3-only callee-saved structures are outside the V1
                    // set; classify_v1 never yields them. Kept exhaustive.
                    return false;
                case StructuralKind::PushEbp:
                case StructuralKind::PopEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::SubEspImm:
                    // Structural forms carry no non-ESP/EBP value. The V1
                    // leaf selection also requires facts.frame_unknown=false.
                    offset += insn.length;
                    continue;
            }
            return false;
        }
        if (classified.facts->role != InsnRole::Direct) {
            return false;
        }

        const auto is_gpr = [](const Operand& op) {
            return op.kind == OperandKind::Reg && op.reg.cls == RegClass::Gpr32 &&
                   op.reg.index < 8;
        };
        if (insn.operand_count == 0 && insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }
        if (insn.operand_count != 2) {
            return false;
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (!is_gpr(dst)) {
            return false;
        }
        const u8 dst_index = dst.reg.index;
        if (insn.op == Op::Mov) {
            if (is_gpr(src)) {
                regs[dst_index] = regs[src.reg.index];
            } else if (src.kind == OperandKind::Imm) {
                regs[dst_index] = static_cast<u32>(src.imm);
            } else {
                return false;
            }
            offset += insn.length;
            continue;
        }
        if (insn.op != Op::Add && insn.op != Op::Sub && insn.op != Op::And &&
            insn.op != Op::Or && insn.op != Op::Xor) {
            return false;
        }
        if ((insn.op == Op::Xor || insn.op == Op::Sub) && is_gpr(src) &&
            src.reg.index == dst_index) {
            regs[dst_index] = 0u;  // zeroing idiom reads neither operand
            offset += insn.length;
            continue;
        }
        std::optional<u32> lhs = regs[dst_index];
        std::optional<u32> rhs;
        if (is_gpr(src)) {
            rhs = regs[src.reg.index];
        } else if (src.kind == OperandKind::Imm) {
            rhs = static_cast<u32>(src.imm);
        } else {
            return false;
        }
        if (!lhs.has_value() || !rhs.has_value()) {
            regs[dst_index] = std::nullopt;
            offset += insn.length;
            continue;
        }
        u32 value = 0;
        switch (insn.op) {
            case Op::Add: value = *lhs + *rhs; break;
            case Op::Sub: value = *lhs - *rhs; break;
            case Op::And: value = *lhs & *rhs; break;
            case Op::Or: value = *lhs | *rhs; break;
            case Op::Xor: value = *lhs ^ *rhs; break;
            default: return false;
        }
        regs[dst_index] = value;
        offset += insn.length;
    }
    return false;
}

// ---- one real-leaf attempt -------------------------------------------------

struct LeafAttempt {
    guest_ea ea = 0;
    u32 length = 0;
    age::engine::abi::FunctionEntry entry;
    age::engine::codegen::LeafCodegenResult result;
};

struct AttemptResult {
    bool selected = false;
    std::optional<Diagnostic> first_pipeline_failure;
};

// Run the existing 03/02/03 pipeline on one candidate byte range. Failures are
// ordinary candidate rejections; the first downstream Diagnostic is kept for
// the no-selection report.
AttemptResult try_candidate(const age::engine::loader::PeImage& image,
                            guest_ea candidate, LeafAttempt* out) {
    AttemptResult attempt;
    u32 length = 0;
    if (!find_plain_ret_range(image, candidate, &length)) {
        return attempt;
    }
    const u32 rva = candidate - image.image_base;
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(rva, &file_offset) ||
        static_cast<u64>(file_offset) + length > image.bytes.size()) {
        return attempt;
    }
    const std::span<const u8> code(
        image.bytes.data() + file_offset, static_cast<std::size_t>(length));
    const guest_ea code_base = candidate;

    Diagnostic diagnostic;
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_leaf_facts(code, code_base, candidate,
                                                  &facts, &diagnostic)) {
        return attempt;
    }

    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_leaf_abi_from_facts(facts, candidate,
                                                     &inferred_abi,
                                                     &diagnostic)) {
        if (!attempt.first_pipeline_failure.has_value()) {
            attempt.first_pipeline_failure = diagnostic;
        }
        return attempt;
    }

    const age::engine::abi::CodeRange range{
        candidate, static_cast<guest_ea>(candidate + length),
        kProbeModuleId, age::engine::abi::RangeRole::NormalBody};

    // Probe-only root fixture. module_id=1/owner=1 are probe assignments (no
    // manifest or module-id allocation); root_kind is OtherAddressTaken
    // because the candidate came from the address-taken byte scan.
    ModuleFnDesc root{};
    root.ea = candidate;
    root.module_id = kProbeModuleId;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    root.export_name = nullptr;
    root.ordinal = 0;
    root.has_ordinal = false;
    root.owner = kProbeRootOwner;
    root.rva = rva;
    if (image.image_base + root.rva != root.ea) {
        Diagnostic invalid = make_diagnostic(
            "input", "v1_real.root_identity",
            "probe root identity mismatch: image_base " + hex32(image.image_base) +
                " + rva " + hex32(root.rva) + " != ea " + hex32(root.ea),
            candidate);
        if (!attempt.first_pipeline_failure.has_value()) {
            attempt.first_pipeline_failure = invalid;
        }
        return attempt;
    }

    age::engine::abi::FunctionTable table;
    std::string error;
    if (!table.insert(root, inferred_abi, range, &error)) {
        Diagnostic invalid = make_diagnostic(
            "plan", "v1_real.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            candidate);
        if (!attempt.first_pipeline_failure.has_value()) {
            attempt.first_pipeline_failure = invalid;
        }
        return attempt;
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(candidate);
    if (entry == nullptr) {
        Diagnostic invalid = make_diagnostic(
            "plan", "v1_real.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", candidate);
        if (!attempt.first_pipeline_failure.has_value()) {
            attempt.first_pipeline_failure = invalid;
        }
        return attempt;
    }

    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_leaf_function(*entry, code, code_base,
                                                      &result, &diagnostic)) {
        if (!attempt.first_pipeline_failure.has_value()) {
            attempt.first_pipeline_failure = diagnostic;
        }
        return attempt;
    }
    if (!eax_returns_zero(code, code_base)) {
        return attempt;
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        Diagnostic invalid = make_diagnostic(
            "emit", "v1_real.emit_empty",
            "generate_leaf_function returned an empty snippet", candidate);
        if (!attempt.first_pipeline_failure.has_value()) {
            attempt.first_pipeline_failure = invalid;
        }
        return attempt;
    }

    out->ea = candidate;
    out->length = length;
    out->entry = *entry;  // probe root has no name; nothing table-owned is used
    out->result = std::move(result);
    attempt.selected = true;
    return attempt;
}

// ---- generated file wrappers ---------------------------------------------

std::string input_comment(const LeafAttempt& attempt,
                          const age::engine::loader::PeImage& image,
                          const age::engine::abi::CodeRange& range) {
    return "// REAL AGE bytes: PE32 x86 asset, SHA-256 " + image.sha256 +
           ".\n"
           "// Selected EA " + hex32(attempt.ea) + " (RVA " + hex32(attempt.entry.rva) +
           ", module id " + std::to_string(attempt.entry.module) +
           " probe assignment; no 01 manifest/module-id allocation exists in "
           "this slice).\n"
           "// Probe-only selection: address-taken candidate scan of 4-byte "
           "aligned words in non-executable section raw bytes + V1 zero-return "
           "straight-line leaf filter (lowest qualifying EA).\n"
           "// Root kind OtherAddressTaken, owner " +
           std::to_string(attempt.entry.root_owner) +
           "; this is NOT product function discovery and NOT a final root "
           "classification.\n"
           "// V1 single-leaf pipeline: ABI inferred by 02 from 03 AbiFacts "
           "(AbiId " +
           std::to_string(attempt.entry.abi_id) +
           " from FunctionTable), code range [" + hex32(range.begin) + ", " +
           hex32(range.end) + ").\n";
}

std::string make_header(const LeafAttempt& attempt,
                        const age::engine::loader::PeImage& image,
                        const age::engine::abi::CodeRange& range) {
    std::string header;
    header += "// Generated by age_engine_v1_real_probe_gen; do not edit.\n";
    header += input_comment(attempt, image, range);
    header += "\n";
    header += "#pragma once\n";
    header += "\n";
    header += "#include \"age/contracts/types.h\"\n";
    header += "\n";
    header += "namespace age::engine::generated {\n";
    header += "\n";
    header += attempt.result.declaration;
    header += "\n";
    header += "\n";
    header += "}  // namespace age::engine::generated\n";
    return header;
}

std::string make_source(const LeafAttempt& attempt,
                        const age::engine::loader::PeImage& image,
                        const age::engine::abi::CodeRange& range) {
    std::string source;
    source += "// Generated by age_engine_v1_real_probe_gen; do not edit.\n";
    source += input_comment(attempt, image, range);
    source += "\n";
    source += "#include \"v1_real_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += attempt.result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: age_engine_v1_real_probe_gen <asset-path> "
                     "<output-dir>\n");
        return 2;
    }
    const std::string asset_path(argv[1]);
    const fs::path output_dir(argv[2]);

    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::load_pe_file(asset_path, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v1_real.load_pe",
            "cannot read/parse the real AGE PE asset: " + error));
    }
    if (image.magic != 0x010Bu || image.machine != 0x014Cu) {
        return report_failure(make_diagnostic(
            "input", "v1_real.pe_identity",
            "real AGE asset is not PE32 x86 (magic/machine mismatch)"));
    }
    if (image.image_base != kAgeImageBase) {
        return report_failure(make_diagnostic(
            "input", "v1_real.image_base",
            "real AGE image base is " + hex32(image.image_base) +
                ", expected " + hex32(kAgeImageBase)));
    }
    bool has_text = false;
    for (const age::engine::loader::PeSection& section : image.sections) {
        if (section.name == ".text" && section.executable() &&
            section.raw_size != 0 && section.vsize != 0) {
            has_text = true;
            break;
        }
    }
    if (!has_text) {
        return report_failure(make_diagnostic(
            "input", "v1_real.text_section",
            "real AGE asset has no executable raw-backed .text section"));
    }
    std::printf("v1 real probe generator: loaded real AGE asset SHA-256 %s\n",
                image.sha256.c_str());

    std::size_t scanned_bytes = 0;
    const std::vector<guest_ea> candidates =
        collect_address_taken_candidates(image, &scanned_bytes);
    if (candidates.empty()) {
        return report_failure(make_diagnostic(
            "input", "v1_real.no_candidates",
            "probe-only address-taken scan found no 32-bit absolute candidate "
            "in executable virtual ranges"));
    }
    std::printf(
        "v1 real probe generator: probe-only address-taken scan: %zu bytes, "
        "%zu unique candidates (not product function discovery/root "
        "classification)\n",
        scanned_bytes, candidates.size());

    LeafAttempt selected;
    std::optional<Diagnostic> first_pipeline_failure;
    std::size_t tried = 0;
    for (const guest_ea candidate : candidates) {
        ++tried;
        LeafAttempt attempt;
        AttemptResult result = try_candidate(image, candidate, &attempt);
        if (!first_pipeline_failure.has_value() &&
            result.first_pipeline_failure.has_value()) {
            first_pipeline_failure = result.first_pipeline_failure;
        }
        if (result.selected) {
            selected = std::move(attempt);
            break;
        }
    }
    if (selected.ea == 0) {
        Diagnostic diagnostic = make_diagnostic(
            "analyze", "v1_real.no_leaf",
            "no address-taken candidate passed the V1 zero-return straight-line "
            "leaf filter (tried " + std::to_string(tried) + " of " +
                std::to_string(candidates.size()) + " candidates); no silent "
                "fallback to synthetic/old-emulator semantics");
        if (first_pipeline_failure.has_value()) {
            print_diagnostic(*first_pipeline_failure);
            diagnostic.reason += "; first pipeline Diagnostic: " +
                                 first_pipeline_failure->code + " " +
                                 first_pipeline_failure->reason;
        }
        return report_failure(diagnostic);
    }

    const age::engine::abi::CodeRange range{
        selected.ea,
        static_cast<guest_ea>(selected.ea + selected.length),
        kProbeModuleId, age::engine::abi::RangeRole::NormalBody};
    if (selected.entry.ea != selected.ea ||
        selected.entry.rva != selected.ea - image.image_base ||
        image.image_base + selected.entry.rva != selected.ea ||
        selected.entry.module != kProbeModuleId ||
        selected.entry.root_owner != kProbeRootOwner ||
        selected.entry.root_kind != age::engine::RootKind::OtherAddressTaken ||
        selected.entry.export_name != nullptr ||
        selected.entry.has_export_ordinal ||
        selected.entry.export_ordinal != 0) {
        return report_failure(make_diagnostic(
            "plan", "v1_real.root_identity",
            "selected probe root identity check failed", selected.ea));
    }

    const std::string header = make_header(selected, image, range);
    const std::string source = make_source(selected, image, range);

    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        return report_io_failure("cannot create output directory '" +
                                 output_dir.string() + "': " + ec.message());
    }
    if (!write_if_changed(output_dir / "v1_real_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v1_real_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(selected.result.symbol);
    std::printf(
        "v1 real probe generator: generated v1_real_leaf.h/v1_real_leaf.cpp "
        "(real AGE bytes; sha256=%s; selected_ea=%s; module=%u; owner=%u; "
        "root_kind=OtherAddressTaken; root_reason=probe-only address-taken "
        "candidate scan + V1 zero-return straight-leaf filter (lowest EA; NOT "
        "product function discovery/root classification; module id 1 is a "
        "probe-only assignment, not a final manifest result); "
        "FnId=%u; AbiId=%u; symbol=%s; qualified_symbol=%s; "
        "code_range=[%s,%s))\n",
        image.sha256.c_str(), hex32(selected.entry.ea).c_str(),
        static_cast<unsigned>(selected.entry.module),
        static_cast<unsigned>(selected.entry.root_owner),
        static_cast<unsigned>(selected.entry.id),
        static_cast<unsigned>(selected.entry.abi_id), symbol_short.c_str(),
        selected.result.symbol.c_str(), hex32(range.begin).c_str(),
        hex32(range.end).c_str());
    return 0;
}
