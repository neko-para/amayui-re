// Module 02 discovery slices S2 (direct call/jmp target root candidates) and
// S3 (address-taken code pointer candidates).
//
// The S2 scan consumes module 03's normalized decoder (decode_instruction) for
// instruction boundaries and branch classification. It does not scan bytes for
// 0xE8/0xE9 opcodes and does not decode a target function body. Only the
// raw-backed span of each executable section is swept; a decoder failure
// advances exactly one byte and is counted (there is no skipped-result or
// silent-fallback path). The S3 scan appended below uses the same decoder and
// the same raw-backed decode discipline.

#include "analysis/function_discovery.h"

#include <algorithm>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "codegen/ir.h"

namespace age::engine::analysis {
namespace {

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

// Classify a target EA against the PE section map. On success, returns true and
// fills the target RVA/section/index. On rejection, returns false with the
// mechanical reason; the caller records the rejected edge.
bool classify_target(const loader::PeImage& image, guest_ea target,
                     const loader::PeSection** out_section, u32* out_rva,
                     u32* out_section_index, TargetRejection* out_reason) {
    if (out_section != nullptr) {
        *out_section = nullptr;
    }
    if (target < image.image_base) {
        *out_reason = TargetRejection::OutsideImage;
        return false;
    }
    const u64 rva64 = static_cast<u64>(target) - image.image_base;
    if (rva64 >= static_cast<u64>(image.size_of_image) ||
        rva64 > 0xFFFFFFFFull) {
        *out_reason = TargetRejection::OutsideImage;
        return false;
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) {
        *out_reason = TargetRejection::NotInSection;
        return false;
    }
    if (!section->executable()) {
        *out_reason = TargetRejection::NotExecutable;
        return false;
    }
    if (out_section != nullptr) {
        *out_section = section;
    }
    *out_rva = rva;
    *out_section_index =
        static_cast<u32>(section - image.sections.data());
    return true;
}

DirectBranchEvidence make_evidence(const codegen::DecodedInsn& insn,
                                   DirectBranchKind kind, u32 source_section_index,
                                   const loader::PeSection& source_section,
                                   guest_ea target_ea) {
    DirectBranchEvidence evidence;
    evidence.kind = kind;
    evidence.source_ea = insn.ea;
    // source_rva is filled by the scanner (it owns image_base/cursor).
    evidence.source_section_index = source_section_index;
    evidence.source_section_name = source_section.name;
    evidence.target_ea = target_ea;
    evidence.mnemonic = insn.mnemonic;
    evidence.length = insn.length;
    evidence.byte_count = std::min<u8>(insn.length, 15);
    std::copy_n(insn.raw.begin(), evidence.byte_count, evidence.bytes.begin());
    return evidence;
}

bool is_direct_call(const codegen::DecodedInsn& insn) {
    // The S0a normalized op table has no Op::Call yet, so the decoder leaves
    // direct `call` as Unclassified while still naming the decoded branch.
    // Require both the decoded direct-branch fact and the decoder's mnemonic;
    // do not accept an opcode byte or an indirect operand.
    return insn.branch == codegen::BranchKind::Direct &&
           insn.op == codegen::Op::Unclassified && insn.mnemonic == "call";
}

bool is_direct_jmp(const codegen::DecodedInsn& insn) {
    return insn.branch == codegen::BranchKind::Direct &&
           insn.op == codegen::Op::Jmp;
}

}  // namespace

bool discover_direct_call_jmp_targets(const loader::PeImage& image,
                                      DirectCallRootDiscovery* out,
                                      std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "direct root discovery output pointer is null");
    }
    *out = DirectCallRootDiscovery{};
    // Scan into a local result; only a successful scan is moved into *out.
    // This keeps the header promise that an error leaves *out cleared (no
    // partial counters/candidates).
    DirectCallRootDiscovery result;

    std::map<guest_ea, FunctionRootCandidate> candidates;
    std::vector<RejectedDirectTarget> rejected;
    std::size_t accepted_edges = 0;
    std::size_t rejected_edges = 0;

    for (std::size_t section_index = 0; section_index < image.sections.size();
         ++section_index) {
        const loader::PeSection& section = image.sections[section_index];
        if (!section.executable()) {
            continue;
        }
        ++result.executable_sections_scanned;

        // Design 01 §3.2 image visibility: only min(raw_size, vsize) bytes are
        // raw-backed, and no virtual tail is decoded. A section with no
        // raw-backed span contributes no instructions.
        u64 span = std::min<u64>(section.vsize, section.raw_size);
        if (section.raw_offset >= image.bytes.size() || span == 0) {
            continue;
        }
        span = std::min<u64>(span, image.bytes.size() - section.raw_offset);

        const u64 span_end = static_cast<u64>(section.va) + span;
        // span_end is the exclusive end of the raw-backed span. Reject
        // span_end == 4 GiB too: the u32 cursor could never reach it and would
        // wrap after 0xFFFFFFFF. The base+span_end check rejects an instruction
        // start whose guest EA would overflow 32 bits.
        if (span_end >= 0x100000000ull ||
            static_cast<u64>(image.image_base) + span_end > 0x100000000ull) {
            return fail(error,
                        "executable section " + section.name +
                            " spans outside the 32-bit guest address space");
        }

        u32 cursor = section.va;
        while (static_cast<u64>(cursor) < span_end) {
            const std::size_t offset =
                static_cast<std::size_t>(section.raw_offset) +
                static_cast<std::size_t>(cursor - section.va);
            const std::size_t available =
                static_cast<std::size_t>(span_end - cursor);
            const guest_ea source_ea =
                static_cast<guest_ea>(image.image_base + cursor);

            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(image.bytes.data() + offset, available),
                source_ea);
            if (!decoded.ok()) {
                // Loud, counted resynchronization: one byte forward, never a
                // guessed instruction length and never a byte-pattern search.
                ++result.decode_failures;
                ++result.resync_bytes;
                ++cursor;
                continue;
            }
            const codegen::DecodedInsn& insn = *decoded.insn;
            ++result.instructions_decoded;

            const bool direct_call = is_direct_call(insn);
            const bool direct_jmp = is_direct_jmp(insn);
            if ((direct_call || direct_jmp) && insn.branch_target.has_value()) {
                const DirectBranchKind kind =
                    direct_call ? DirectBranchKind::Call : DirectBranchKind::Jmp;
                if (direct_call) {
                    ++result.direct_call_sites;
                } else {
                    ++result.direct_jmp_sites;
                }
                DirectBranchEvidence evidence =
                    make_evidence(insn, kind, static_cast<u32>(section_index),
                                  section, *insn.branch_target);
                evidence.source_rva = cursor;

                const loader::PeSection* target_section = nullptr;
                u32 target_rva = 0;
                u32 target_section_index = 0;
                TargetRejection reason = TargetRejection::OutsideImage;
                if (!classify_target(image, *insn.branch_target,
                                     &target_section, &target_rva,
                                     &target_section_index, &reason)) {
                    RejectedDirectTarget rejected_target;
                    rejected_target.evidence = std::move(evidence);
                    rejected_target.reason = reason;
                    rejected.push_back(std::move(rejected_target));
                    ++rejected_edges;
                } else {
                    FunctionRootCandidate& candidate =
                        candidates[*insn.branch_target];
                    if (candidate.evidence.empty()) {
                        candidate.ea = *insn.branch_target;
                        candidate.rva = target_rva;
                        candidate.section_index = target_section_index;
                        candidate.section_name = target_section->name;
                    }
                    candidate.evidence.push_back(std::move(evidence));
                    ++accepted_edges;
                }
            }
            cursor += insn.length;
        }
    }

    result.candidates.reserve(candidates.size());
    for (auto& [target_ea, candidate] : candidates) {
        std::sort(candidate.evidence.begin(), candidate.evidence.end(),
                  [](const DirectBranchEvidence& a,
                     const DirectBranchEvidence& b) {
                      if (a.source_ea != b.source_ea) {
                          return a.source_ea < b.source_ea;
                      }
                      return a.kind < b.kind;
                  });
        result.candidates.push_back(std::move(candidate));
    }
    std::stable_sort(rejected.begin(), rejected.end(),
                     [](const RejectedDirectTarget& a,
                        const RejectedDirectTarget& b) {
                         return a.evidence.source_ea < b.evidence.source_ea;
                     });
    result.rejected = std::move(rejected);
    result.accepted_edges = accepted_edges;
    result.rejected_edges = rejected_edges;
    *out = std::move(result);
    return true;
}

namespace {

bool classify_address_target(const loader::PeImage& image, guest_ea target,
                             const loader::PeSection** out_section,
                             u32* out_rva, u32* out_section_index,
                             AddressTakenRejection* out_reason) {
    TargetRejection direct_reason = TargetRejection::OutsideImage;
    if (classify_target(image, target, out_section, out_rva,
                        out_section_index, &direct_reason)) {
        return true;
    }
    switch (direct_reason) {
        case TargetRejection::OutsideImage:
            *out_reason = AddressTakenRejection::OutsideImage;
            break;
        case TargetRejection::NotInSection:
            *out_reason = AddressTakenRejection::NotInSection;
            break;
        case TargetRejection::NotExecutable:
            *out_reason = AddressTakenRejection::NotExecutable;
            break;
    }
    return false;
}

u32 read_u32_le(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

AddressTakenClassification strongest_classification(
    AddressTakenClassification a, AddressTakenClassification b) {
    const auto rank = [](AddressTakenClassification c) {
        switch (c) {
            case AddressTakenClassification::T_FNPTR: return 2;
            case AddressTakenClassification::Pending: return 1;
            case AddressTakenClassification::T_DATA: return 0;
        }
        return 0;
    };
    return rank(a) >= rank(b) ? a : b;
}

AddressTakenEvidence make_code_evidence(const codegen::DecodedInsn& insn,
                                        u8 operand_index,
                                        AddressTakenSourceKind kind,
                                        u32 source_rva, u32 source_section_index,
                                        const loader::PeSection& source_section,
                                        guest_ea target_ea, u32 raw_value) {
    AddressTakenEvidence evidence;
    evidence.source_kind = kind;
    evidence.classification = AddressTakenClassification::Pending;
    evidence.source_is_code = true;
    evidence.source_ea = insn.ea;
    evidence.source_rva = source_rva;
    evidence.source_section_index = source_section_index;
    evidence.source_section_name = source_section.name;
    evidence.target_ea = target_ea;
    evidence.raw_value = raw_value;
    evidence.mnemonic = insn.mnemonic;
    evidence.operand_index = operand_index;
    evidence.length = insn.length;
    evidence.byte_count = std::min<u8>(insn.length, 15);
    std::copy_n(insn.raw.begin(), evidence.byte_count, evidence.bytes.begin());
    return evidence;
}

AddressTakenEvidence make_data_evidence(const loader::PeImage& image,
                                        u32 source_rva,
                                        u32 source_section_index,
                                        const loader::PeSection& source_section,
                                        guest_ea target_ea, u32 raw_value,
                                        AddressTakenClassification classification,
                                        u32 run_length, guest_ea run_start_ea) {
    AddressTakenEvidence evidence;
    evidence.source_kind = AddressTakenSourceKind::DataWord;
    evidence.classification = classification;
    evidence.source_is_code = false;
    evidence.source_ea = static_cast<guest_ea>(image.image_base) + source_rva;
    evidence.source_rva = source_rva;
    evidence.source_section_index = source_section_index;
    evidence.source_section_name = source_section.name;
    evidence.target_ea = target_ea;
    evidence.raw_value = raw_value;
    evidence.data_run_length = run_length;
    evidence.data_run_start_ea = run_start_ea;
    return evidence;
}

void add_candidate(std::map<guest_ea, AddressTakenCandidate>& candidates,
                   const loader::PeSection& target_section, u32 target_rva,
                   u32 target_section_index, AddressTakenEvidence evidence,
                   AddressTakenDiscovery* result) {
    const guest_ea target = evidence.target_ea;
    AddressTakenCandidate& candidate = candidates[target];
    if (candidate.evidence.empty()) {
        candidate.ea = target;
        candidate.rva = target_rva;
        candidate.section_index = target_section_index;
        candidate.section_name = target_section.name;
        candidate.classification = evidence.classification;
    } else {
        candidate.classification = strongest_classification(
            candidate.classification, evidence.classification);
    }
    switch (evidence.classification) {
        case AddressTakenClassification::T_FNPTR:
            ++result->fnptr_edges;
            break;
        case AddressTakenClassification::T_DATA:
            ++result->data_edges;
            break;
        case AddressTakenClassification::Pending:
            ++result->pending_edges;
            break;
    }
    ++result->accepted_edges;
    candidate.evidence.push_back(std::move(evidence));
}

void add_rejected(AddressTakenDiscovery* result, AddressTakenEvidence evidence,
                  AddressTakenRejection reason) {
    switch (reason) {
        case AddressTakenRejection::OutsideImage:
            ++result->rejected_outside_image;
            break;
        case AddressTakenRejection::NotInSection:
            ++result->rejected_not_in_section;
            break;
        case AddressTakenRejection::NotExecutable:
            ++result->rejected_not_executable;
            break;
    }
    ++result->rejected_edges;
    RejectedAddressTakenTarget rejected;
    rejected.evidence = std::move(evidence);
    rejected.reason = reason;
    result->rejected.push_back(std::move(rejected));
}

}  // namespace

bool discover_address_taken_targets(const loader::PeImage& image,
                                    AddressTakenDiscovery* out,
                                    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "address-taken discovery output pointer is null");
    }
    *out = AddressTakenDiscovery{};
    AddressTakenDiscovery result;

    std::map<guest_ea, AddressTakenCandidate> candidates;

    // Code pass: decoded 32-bit absolute immediates and absolute `lea`
    // operands only. This uses the same raw-backed span and one-byte resync as
    // S2; it never scans raw bytes for opcode patterns.
    for (std::size_t section_index = 0; section_index < image.sections.size();
         ++section_index) {
        const loader::PeSection& section = image.sections[section_index];
        if (!section.executable()) {
            continue;
        }
        ++result.executable_sections_scanned;
        u64 span = std::min<u64>(section.vsize, section.raw_size);
        if (section.raw_offset >= image.bytes.size() || span == 0) {
            continue;
        }
        span = std::min<u64>(span, image.bytes.size() - section.raw_offset);
        const u64 span_end = static_cast<u64>(section.va) + span;
        if (span_end >= 0x100000000ull ||
            static_cast<u64>(image.image_base) + span_end > 0x100000000ull) {
            return fail(error,
                        "executable section " + section.name +
                            " spans outside the 32-bit guest address space");
        }

        u32 cursor = section.va;
        while (static_cast<u64>(cursor) < span_end) {
            const std::size_t offset =
                static_cast<std::size_t>(section.raw_offset) +
                static_cast<std::size_t>(cursor - section.va);
            const std::size_t available =
                static_cast<std::size_t>(span_end - cursor);
            const guest_ea source_ea =
                static_cast<guest_ea>(image.image_base + cursor);
            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(image.bytes.data() + offset, available),
                source_ea);
            if (!decoded.ok()) {
                ++result.decode_failures;
                ++result.resync_bytes;
                ++cursor;
                continue;
            }
            const codegen::DecodedInsn& insn = *decoded.insn;
            ++result.instructions_decoded;

            for (u8 operand_index = 0; operand_index < insn.operand_count;
                 ++operand_index) {
                const codegen::Operand& operand = insn.operands[operand_index];
                AddressTakenSourceKind source_kind =
                    AddressTakenSourceKind::CodeImmediate;
                guest_ea target_ea = 0;
                bool is_address_value = false;
                if (operand.kind == codegen::OperandKind::Imm &&
                    operand.imm_width_bits == 32 && !operand.imm_relative) {
                    ++result.code_immediate_operands;
                    target_ea = static_cast<guest_ea>(operand.imm);
                    is_address_value = true;
                } else if (insn.op == codegen::Op::Lea &&
                           operand.kind == codegen::OperandKind::Mem &&
                           !operand.mem.has_base && !operand.mem.has_index &&
                           operand.mem.has_disp) {
                    ++result.code_lea_absolute_operands;
                    source_kind = AddressTakenSourceKind::CodeLeaAbsolute;
                    target_ea = static_cast<guest_ea>(operand.mem.disp);
                    is_address_value = true;
                }
                if (!is_address_value) {
                    continue;
                }
                AddressTakenEvidence evidence = make_code_evidence(
                    insn, operand_index, source_kind, cursor,
                    static_cast<u32>(section_index), section, target_ea,
                    target_ea);
                const loader::PeSection* target_section = nullptr;
                u32 target_rva = 0;
                u32 target_section_index = 0;
                AddressTakenRejection reason = AddressTakenRejection::OutsideImage;
                if (classify_address_target(image, target_ea, &target_section,
                                    &target_rva, &target_section_index,
                                    &reason)) {
                    add_candidate(candidates, *target_section, target_rva,
                                  target_section_index, std::move(evidence),
                                  &result);
                } else if (reason == AddressTakenRejection::OutsideImage) {
                    ++result.code_values_outside_image;
                } else {
                    add_rejected(&result, std::move(evidence), reason);
                }
            }
            cursor += insn.length;
        }
    }

    // Data pass: aligned 32-bit words in non-executable sections only.
    // Executable-section bytes are code/switch-table space (module 03's
    // problem), so they are not swept as data pointers.
    for (std::size_t section_index = 0; section_index < image.sections.size();
         ++section_index) {
        const loader::PeSection& section = image.sections[section_index];
        if (section.executable()) {
            continue;
        }
        ++result.non_executable_sections_scanned;
        u64 span = std::min<u64>(section.vsize, section.raw_size);
        if (section.raw_offset >= image.bytes.size() || span == 0) {
            continue;
        }
        span = std::min<u64>(span, image.bytes.size() - section.raw_offset);
        const u64 span_end = static_cast<u64>(section.va) + span;
        if (span_end >= 0x100000000ull ||
            static_cast<u64>(image.image_base) + span_end > 0x100000000ull) {
            return fail(error,
                        "non-executable section " + section.name +
                            " spans outside the 32-bit guest address space");
        }
        const u64 first_rva = (static_cast<u64>(section.va) + 3u) & ~u64{3};
        if (first_rva >= span_end) {
            continue;
        }
        const std::size_t word_count =
            static_cast<std::size_t>((span_end - first_rva) / 4u);
        if (word_count == 0) {
            continue;
        }
        std::vector<u32> words(word_count);
        std::vector<u8> code_target(word_count, 0);
        for (std::size_t i = 0; i < word_count; ++i) {
            const u64 rva64 = first_rva + static_cast<u64>(i) * 4u;
            const u32 rva = static_cast<u32>(rva64);
            // Resource data is not a vtable/function-pointer table. A pair of
            // resource bytes can accidentally decode as two code-range
            // values; skip the PE resource directory range (01 metadata).
            if (image.resource_rva != 0 && image.resource_size != 0 &&
                rva64 >= static_cast<u64>(image.resource_rva) &&
                rva64 < static_cast<u64>(image.resource_rva) +
                            static_cast<u64>(image.resource_size)) {
                ++result.data_words_resource_skipped;
                continue;
            }
            const std::size_t offset =
                static_cast<std::size_t>(section.raw_offset) +
                static_cast<std::size_t>(rva64 - section.va);
            const u32 value = read_u32_le(image.bytes.data() + offset);
            words[i] = value;
            ++result.data_words_scanned;
            const loader::PeSection* target_section = nullptr;
            u32 target_rva = 0;
            u32 target_section_index = 0;
            AddressTakenRejection reason = AddressTakenRejection::OutsideImage;
            if (classify_address_target(image, static_cast<guest_ea>(value),
                                &target_section, &target_rva,
                                &target_section_index, &reason)) {
                code_target[i] = 1;
                ++result.data_words_in_image;
            } else if (reason != AddressTakenRejection::OutsideImage) {
                ++result.data_words_in_image;
            } else {
                ++result.data_words_outside_image;
            }
        }

        // Runs of consecutive aligned code-pointer words in this section.
        std::vector<u8> seen(word_count, 0);
        std::size_t i = 0;
        while (i < word_count) {
            if (code_target[i] == 0) {
                ++i;
                continue;
            }
            std::size_t j = i;
            while (j < word_count && code_target[j] != 0) {
                ++j;
            }
            const u32 run_length = static_cast<u32>(j - i);
            const AddressTakenClassification classification =
                run_length >= 2 ? AddressTakenClassification::T_FNPTR
                                : AddressTakenClassification::T_DATA;
            const guest_ea run_start_ea = static_cast<guest_ea>(
                image.image_base + first_rva + static_cast<u64>(i) * 4u);
            for (std::size_t k = i; k < j; ++k) {
                seen[k] = 1;
                const u32 rva = static_cast<u32>(first_rva +
                                                 static_cast<u64>(k) * 4u);
                const guest_ea target = static_cast<guest_ea>(words[k]);
                const loader::PeSection* target_section = nullptr;
                u32 target_rva = 0;
                u32 target_section_index = 0;
                AddressTakenRejection reason = AddressTakenRejection::OutsideImage;
                if (!classify_address_target(image, target, &target_section,
                                     &target_rva, &target_section_index,
                                     &reason)) {
                    continue;  // unreachable: code_target[k] was set
                }
                AddressTakenEvidence evidence = make_data_evidence(
                    image, rva, static_cast<u32>(section_index), section,
                    target, words[k], classification, run_length,
                    run_start_ea);
                add_candidate(candidates, *target_section, target_rva,
                              target_section_index, std::move(evidence),
                              &result);
            }
            i = j;
        }

        // Rejected image-address words (non-executable section/gap targets).
        for (std::size_t k = 0; k < word_count; ++k) {
            if (seen[k] != 0) {
                continue;
            }
            const guest_ea target = static_cast<guest_ea>(words[k]);
            const loader::PeSection* target_section = nullptr;
            u32 target_rva = 0;
            u32 target_section_index = 0;
            AddressTakenRejection reason = AddressTakenRejection::OutsideImage;
            if (classify_address_target(image, target, &target_section, &target_rva,
                                &target_section_index, &reason)) {
                continue;  // unreachable: seen covers code targets
            }
            if (reason == AddressTakenRejection::OutsideImage) {
                continue;
            }
            const u32 rva = static_cast<u32>(first_rva +
                                             static_cast<u64>(k) * 4u);
            AddressTakenEvidence evidence = make_data_evidence(
                image, rva, static_cast<u32>(section_index), section, target,
                words[k], AddressTakenClassification::T_DATA, 0, 0);
            add_rejected(&result, std::move(evidence), reason);
        }
    }

    result.candidates.reserve(candidates.size());
    for (auto& [target_ea, candidate] : candidates) {
        std::sort(candidate.evidence.begin(), candidate.evidence.end(),
                  [](const AddressTakenEvidence& a,
                     const AddressTakenEvidence& b) {
                      if (a.source_ea != b.source_ea) {
                          return a.source_ea < b.source_ea;
                      }
                      if (a.source_kind != b.source_kind) {
                          return a.source_kind < b.source_kind;
                      }
                      return a.operand_index < b.operand_index;
                  });
        result.candidates.push_back(std::move(candidate));
    }
    std::stable_sort(result.rejected.begin(), result.rejected.end(),
                     [](const RejectedAddressTakenTarget& a,
                        const RejectedAddressTakenTarget& b) {
                         if (a.evidence.source_ea != b.evidence.source_ea) {
                             return a.evidence.source_ea < b.evidence.source_ea;
                         }
                         return a.evidence.source_kind < b.evidence.source_kind;
                     });
    *out = std::move(result);
    return true;
}


namespace {

std::string_view trim_lst_text(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
        return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

bool parse_lst_hex(std::string_view digits, u64* out) {
    if (digits.empty() || digits.size() > 8) {
        return false;
    }
    u64 value = 0;
    for (const char c : digits) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<unsigned>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<unsigned>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<unsigned>(c - 'A' + 10);
        } else {
            return false;
        }
        value = value * 16u + digit;
    }
    *out = value;
    return true;
}

bool parse_lst_ea_prefix(std::string_view line, guest_ea* out_ea,
                         std::string_view* out_rest) {
    const std::size_t whitespace = line.find_first_of(" \t");
    const std::string_view token =
        whitespace == std::string_view::npos ? line : line.substr(0, whitespace);
    const std::size_t colon = token.find(':');
    if (colon == std::string_view::npos || colon == 0 ||
        token.find(':', colon + 1) != std::string_view::npos) {
        return false;
    }
    const std::string_view hex = token.substr(colon + 1);
    // IDA lists every EA as exactly 8 hex digits. Accepting shorter/longer
    // forms would silently mis-parse truncated or concatenated EAs.
    if (hex.size() != 8) {
        return false;
    }
    u64 value = 0;
    if (!parse_lst_hex(hex, &value)) {
        return false;
    }
    *out_ea = static_cast<guest_ea>(value);
    *out_rest = whitespace == std::string_view::npos
                    ? std::string_view{}
                    : trim_lst_text(line.substr(whitespace + 1));
    return true;
}

std::string parse_lst_proc_name(std::string_view rest) {
    const std::size_t pos = rest.find(" proc near");
    if (pos == std::string_view::npos) {
        return {};
    }
    return std::string(trim_lst_text(rest.substr(0, pos)));
}

std::string parse_lst_endp_name(std::string_view rest) {
    const std::size_t pos = rest.find(" endp");
    if (pos == std::string_view::npos) {
        return {};
    }
    return std::string(trim_lst_text(rest.substr(0, pos)));
}

std::string parse_lst_after_marker(std::string_view line,
                                   std::string_view marker) {
    const std::size_t pos = line.find(marker);
    if (pos == std::string_view::npos) {
        return {};
    }
    return std::string(trim_lst_text(line.substr(pos + marker.size())));
}

std::string parse_lst_collapsed_name(std::string_view line,
                                     std::string_view marker) {
    const std::size_t pos = line.find(marker);
    if (pos == std::string_view::npos) {
        return {};
    }
    const std::string_view after = line.substr(pos + marker.size());
    std::size_t end = after.find(". PRESS");
    if (end == std::string_view::npos) {
        end = after.find(']');
    }
    if (end == std::string_view::npos) {
        end = after.size();
    }
    return std::string(trim_lst_text(after.substr(0, end)));
}

bool parse_lst_collapsed_byte_size(std::string_view line, u32* out_size) {
    const std::size_t open = line.find('[');
    if (open == std::string_view::npos) {
        return false;
    }
    const std::size_t bytes = line.find(" BYTES:", open + 1);
    if (bytes == std::string_view::npos || bytes <= open + 1) {
        return false;
    }
    const std::string_view digits =
        trim_lst_text(line.substr(open + 1, bytes - open - 1));
    u64 value = 0;
    if (!parse_lst_hex(digits, &value) || value > 0xFFFFFFFFull) {
        return false;
    }
    *out_size = static_cast<u32>(value);
    return true;
}

enum class LstLineRole : u8 {
    None,
    ProcNear,
    CollapsedFunction,
    StartOfFunctionChunk,
    CollapsedChunk,
    LocationLabel,
    AdditionalParent,
    EndChunk,
    Endp,
};

LstLineRole detect_lst_line_role(std::string_view line) {
    if (line.find("ADDITIONAL PARENT FUNCTION ") != std::string_view::npos) {
        return LstLineRole::AdditionalParent;
    }
    if (line.find("END OF FUNCTION CHUNK FOR ") != std::string_view::npos) {
        return LstLineRole::EndChunk;
    }
    if (line.find("START OF FUNCTION CHUNK FOR ") != std::string_view::npos) {
        return LstLineRole::StartOfFunctionChunk;
    }
    if (line.find("BYTES: COLLAPSED CHUNK OF FUNCTION ") !=
        std::string_view::npos) {
        return LstLineRole::CollapsedChunk;
    }
    if (line.find("BYTES: COLLAPSED FUNCTION ") != std::string_view::npos) {
        return LstLineRole::CollapsedFunction;
    }
    if (line.find(" endp") != std::string_view::npos) {
        return LstLineRole::Endp;
    }
    if (trim_lst_text(line).ends_with(" proc near")) {
        return LstLineRole::ProcNear;
    }
    return LstLineRole::None;
}

struct LstDecodeOutcome {
    LstPeCheck pe;
    LstRejectionReason reason = LstRejectionReason::OutsideImage;
    bool decoded = false;
};

LstDecodeOutcome decode_lst_target(const loader::PeImage& image,
                                   guest_ea target) {
    LstDecodeOutcome outcome;
    if (target < image.image_base) {
        return outcome;
    }
    const u64 rva64 = static_cast<u64>(target) - image.image_base;
    if (rva64 >= static_cast<u64>(image.size_of_image) ||
        rva64 > 0xFFFFFFFFull) {
        return outcome;
    }
    const u32 rva = static_cast<u32>(rva64);
    outcome.pe.in_image = true;
    outcome.pe.rva = rva;
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) {
        outcome.reason = LstRejectionReason::NotInSection;
        return outcome;
    }
    outcome.pe.in_section = true;
    outcome.pe.section_index =
        static_cast<u32>(section - image.sections.data());
    outcome.pe.section_name = section->name;
    if (!section->executable()) {
        outcome.reason = LstRejectionReason::NotExecutable;
        return outcome;
    }
    outcome.pe.executable_section = true;
    u64 span = std::min<u64>(section->vsize, section->raw_size);
    if (section->raw_offset >= image.bytes.size()) {
        outcome.reason = LstRejectionReason::NotRawBacked;
        return outcome;
    }
    span = std::min<u64>(span, image.bytes.size() - section->raw_offset);
    const u64 offset_in_section = static_cast<u64>(rva) - section->va;
    if (offset_in_section >= span) {
        outcome.reason = LstRejectionReason::NotRawBacked;
        return outcome;
    }
    outcome.pe.raw_backed = true;
    const std::size_t offset =
        static_cast<std::size_t>(section->raw_offset) +
        static_cast<std::size_t>(offset_in_section);
    const std::size_t available = static_cast<std::size_t>(span - offset_in_section);
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(image.bytes.data() + offset, available), target);
    if (!decoded.ok()) {
        outcome.reason = LstRejectionReason::DecodeFailed;
        return outcome;
    }
    const codegen::DecodedInsn& insn = *decoded.insn;
    outcome.pe.decodable = true;
    outcome.pe.instruction_length = insn.length;
    outcome.pe.mnemonic = insn.mnemonic;
    outcome.pe.byte_count = std::min<u8>(insn.length, 15);
    std::copy_n(insn.raw.begin(), outcome.pe.byte_count,
                outcome.pe.bytes.begin());
    outcome.decoded = true;
    return outcome;
}

bool build_lst_instruction_boundaries(const loader::PeImage& image,
                                      std::set<guest_ea>* out_boundaries,
                                      std::size_t* out_sections_scanned,
                                      std::string* error) {
    out_boundaries->clear();
    *out_sections_scanned = 0;
    for (const loader::PeSection& section : image.sections) {
        if (!section.executable()) {
            continue;
        }
        ++*out_sections_scanned;
        u64 span = std::min<u64>(section.vsize, section.raw_size);
        if (section.raw_offset >= image.bytes.size() || span == 0) {
            continue;
        }
        span = std::min<u64>(span, image.bytes.size() - section.raw_offset);
        const u64 span_end = static_cast<u64>(section.va) + span;
        if (span_end >= 0x100000000ull ||
            static_cast<u64>(image.image_base) + span_end > 0x100000000ull) {
            return fail(error,
                        "executable section " + section.name +
                            " spans outside the 32-bit guest address space");
        }
        u32 cursor = section.va;
        while (static_cast<u64>(cursor) < span_end) {
            const std::size_t offset =
                static_cast<std::size_t>(section.raw_offset) +
                static_cast<std::size_t>(cursor - section.va);
            const std::size_t available =
                static_cast<std::size_t>(span_end - cursor);
            const guest_ea source_ea =
                static_cast<guest_ea>(image.image_base + cursor);
            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(image.bytes.data() + offset, available),
                source_ea);
            if (!decoded.ok()) {
                ++cursor;
                continue;
            }
            out_boundaries->insert(source_ea);
            cursor += decoded.insn->length;
        }
    }
    return true;
}

struct LstValidation {
    bool accepted = false;
    LstRejectionReason reason = LstRejectionReason::OutsideImage;
    LstPeCheck pe;
};

LstValidation validate_lst_marker(const loader::PeImage& image, guest_ea ea,
                                  const std::set<guest_ea>& boundaries) {
    LstValidation validation;
    LstDecodeOutcome outcome = decode_lst_target(image, ea);
    validation.pe = outcome.pe;
    if (!outcome.decoded) {
        validation.reason = outcome.reason;
        return validation;
    }
    validation.pe.instruction_boundary =
        boundaries.find(ea) != boundaries.end();
    if (!validation.pe.instruction_boundary) {
        validation.reason = LstRejectionReason::NotInstructionBoundary;
        return validation;
    }
    validation.accepted = true;
    return validation;
}

}  // namespace
bool discover_lst_function_candidates(const loader::PeImage& image,
                                      std::string_view lst_text,
                                      LstCandidateDiscovery* out,
                                      std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "lst candidate discovery output pointer is null");
    }
    *out = LstCandidateDiscovery{};
    LstCandidateDiscovery result;

    std::set<guest_ea> instruction_boundaries;
    if (!build_lst_instruction_boundaries(
            image, &instruction_boundaries,
            &result.executable_sections_scanned, error)) {
        return false;
    }
    result.instruction_boundaries = instruction_boundaries.size();

    struct LstRawMarker {
        LstMarkerKind kind = LstMarkerKind::ProcNear;
        guest_ea ea = 0;
        std::size_t line_no = 0;
        std::string source_line;
        std::string name;
        std::vector<std::string> parent_names;
        bool has_collapsed_byte_size = false;
        u32 collapsed_byte_size = 0;
        bool has_end_marker = false;
        guest_ea end_marker_ea = 0;
    };

    std::vector<LstRawMarker> raw_markers;
    std::vector<std::size_t> open_chunks;
    std::map<std::string, std::vector<std::size_t>> open_procs;

    auto add_parse_issue = [&](std::size_t line_no, std::string_view source,
                               std::string reason) {
        LstParseIssue issue;
        issue.line_no = line_no;
        issue.source_line = std::string(trim_lst_text(source));
        issue.reason = std::move(reason);
        result.parse_issues.push_back(std::move(issue));
    };

    std::size_t line_start = 0;
    std::size_t line_no = 0;
    while (line_start <= lst_text.size()) {
        const std::size_t newline = lst_text.find('\n', line_start);
        const std::size_t line_end =
            newline == std::string_view::npos ? lst_text.size() : newline;
        std::string_view line =
            lst_text.substr(line_start, line_end - line_start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        ++line_no;
        ++result.lines_scanned;

        LstLineRole role = detect_lst_line_role(line);
        guest_ea ea = 0;
        std::string_view rest;
        const bool ea_ok = parse_lst_ea_prefix(line, &ea, &rest);
        std::string implicit_loc_name;

        if (role == LstLineRole::None) {
            if (!ea_ok || !rest.starts_with("loc_")) {
                if (newline == std::string_view::npos) {
                    break;
                }
                line_start = newline + 1;
                continue;
            }
            const std::size_t colon = rest.find(':');
            if (colon == std::string_view::npos) {
                if (newline == std::string_view::npos) {
                    break;
                }
                line_start = newline + 1;
                continue;
            }
            role = LstLineRole::LocationLabel;
            implicit_loc_name =
                std::string(trim_lst_text(rest.substr(0, colon)));
        } else if (!ea_ok) {
            add_parse_issue(
                line_no, line,
                "marker line has no 8-hex-digit EA prefix after <segment>:");
            if (newline == std::string_view::npos) {
                break;
            }
            line_start = newline + 1;
            continue;
        }

        const std::string source_line(trim_lst_text(line));
        switch (role) {
            case LstLineRole::ProcNear: {
                LstRawMarker marker;
                marker.kind = LstMarkerKind::ProcNear;
                marker.ea = ea;
                marker.line_no = line_no;
                marker.source_line = source_line;
                marker.name = parse_lst_proc_name(rest);
                const std::size_t index = raw_markers.size();
                raw_markers.push_back(std::move(marker));
                open_procs[raw_markers[index].name].push_back(index);
                ++result.proc_markers;
                break;
            }
            case LstLineRole::CollapsedFunction: {
                LstRawMarker marker;
                marker.kind = LstMarkerKind::CollapsedFunction;
                marker.ea = ea;
                marker.line_no = line_no;
                marker.source_line = source_line;
                marker.name = parse_lst_collapsed_name(
                    line, "BYTES: COLLAPSED FUNCTION ");
                if (parse_lst_collapsed_byte_size(
                        line, &marker.collapsed_byte_size)) {
                    marker.has_collapsed_byte_size = true;
                } else {
                    add_parse_issue(
                        line_no, line,
                        "COLLAPSED FUNCTION marker has no valid [NN BYTES]");
                }
                raw_markers.push_back(std::move(marker));
                ++result.collapsed_function_markers;
                break;
            }
            case LstLineRole::StartOfFunctionChunk: {
                LstRawMarker marker;
                marker.kind = LstMarkerKind::StartOfFunctionChunk;
                marker.ea = ea;
                marker.line_no = line_no;
                marker.source_line = source_line;
                marker.name = parse_lst_after_marker(
                    line, "START OF FUNCTION CHUNK FOR ");
                marker.parent_names.push_back(marker.name);
                const std::size_t index = raw_markers.size();
                raw_markers.push_back(std::move(marker));
                open_chunks.push_back(index);
                ++result.start_chunk_markers;
                break;
            }
            case LstLineRole::CollapsedChunk: {
                LstRawMarker marker;
                marker.kind = LstMarkerKind::CollapsedChunk;
                marker.ea = ea;
                marker.line_no = line_no;
                marker.source_line = source_line;
                marker.name = parse_lst_collapsed_name(
                    line, "BYTES: COLLAPSED CHUNK OF FUNCTION ");
                marker.parent_names.push_back(marker.name);
                if (parse_lst_collapsed_byte_size(
                        line, &marker.collapsed_byte_size)) {
                    marker.has_collapsed_byte_size = true;
                } else {
                    add_parse_issue(
                        line_no, line,
                        "COLLAPSED CHUNK marker has no valid [NN BYTES]");
                }
                raw_markers.push_back(std::move(marker));
                ++result.collapsed_chunk_markers;
                break;
            }
            case LstLineRole::LocationLabel: {
                LstRawMarker marker;
                marker.kind = LstMarkerKind::LocationLabel;
                marker.ea = ea;
                marker.line_no = line_no;
                marker.source_line = source_line;
                marker.name = implicit_loc_name;
                raw_markers.push_back(std::move(marker));
                ++result.loc_label_markers;
                break;
            }
            case LstLineRole::AdditionalParent: {
                const std::string name = parse_lst_after_marker(
                    line, "ADDITIONAL PARENT FUNCTION ");
                ++result.additional_parent_lines;
                if (open_chunks.empty()) {
                    add_parse_issue(
                        line_no, line,
                        "ADDITIONAL PARENT FUNCTION without an open chunk");
                } else {
                    raw_markers[open_chunks.back()].parent_names.push_back(name);
                }
                break;
            }
            case LstLineRole::EndChunk: {
                const std::string name = parse_lst_after_marker(
                    line, "END OF FUNCTION CHUNK FOR ");
                ++result.end_chunk_lines;
                if (open_chunks.empty()) {
                    add_parse_issue(
                        line_no, line,
                        "END OF FUNCTION CHUNK without an open chunk");
                    break;
                }
                const std::size_t index = open_chunks.back();
                open_chunks.pop_back();
                const auto& parents = raw_markers[index].parent_names;
                if (std::find(parents.begin(), parents.end(), name) ==
                    parents.end()) {
                    add_parse_issue(
                        line_no, line,
                        "END OF FUNCTION CHUNK owner does not match the open "
                        "chunk's START/parent markers");
                }
                raw_markers[index].has_end_marker = true;
                raw_markers[index].end_marker_ea = ea;
                break;
            }
            case LstLineRole::Endp: {
                const std::string name = parse_lst_endp_name(rest);
                ++result.endp_lines;
                auto it = open_procs.find(name);
                if (it == open_procs.end() || it->second.empty()) {
                    add_parse_issue(
                        line_no, line,
                        "endp line does not match an open proc marker");
                    break;
                }
                const std::size_t index = it->second.back();
                it->second.pop_back();
                raw_markers[index].has_end_marker = true;
                raw_markers[index].end_marker_ea = ea;
                break;
            }
            case LstLineRole::None:
                break;
        }

        if (newline == std::string_view::npos) {
            break;
        }
        line_start = newline + 1;
    }

    auto kind_rank = [](LstMarkerKind kind) {
        switch (kind) {
            case LstMarkerKind::ProcNear: return 4;
            case LstMarkerKind::CollapsedFunction: return 3;
            case LstMarkerKind::StartOfFunctionChunk: return 2;
            case LstMarkerKind::CollapsedChunk: return 1;
            case LstMarkerKind::LocationLabel: return 0;
        }
        return 0;
    };
    auto is_function_start = [](LstMarkerKind kind) {
        return kind == LstMarkerKind::ProcNear ||
               kind == LstMarkerKind::CollapsedFunction;
    };
    auto is_chunk = [](LstMarkerKind kind) {
        return kind == LstMarkerKind::StartOfFunctionChunk ||
               kind == LstMarkerKind::CollapsedChunk;
    };

    std::map<guest_ea, LstCandidate> candidates;
    for (const LstRawMarker& raw : raw_markers) {
        LstEvidence evidence;
        evidence.kind = raw.kind;
        evidence.ea = raw.ea;
        evidence.line_no = raw.line_no;
        evidence.source_line = raw.source_line;
        evidence.name = raw.name;
        evidence.parent_names = raw.parent_names;
        evidence.range.start_ea = raw.ea;

        if (raw.has_collapsed_byte_size) {
            const u64 end = static_cast<u64>(raw.ea) + raw.collapsed_byte_size;
            if (end > 0xFFFFFFFFull) {
                add_parse_issue(
                    raw.line_no, raw.source_line,
                    "collapsed byte-size range ends outside the 32-bit EA space");
            } else {
                evidence.range.end_ea = static_cast<guest_ea>(end);
                evidence.range.has_end = true;
                evidence.range.end_is_exclusive = true;
                evidence.range.end_kind = LstRangeEndKind::CollapsedByteSize;
                evidence.range.declared_byte_size = raw.collapsed_byte_size;
            }
        } else if (raw.has_end_marker) {
            evidence.range.end_kind =
                raw.kind == LstMarkerKind::ProcNear
                    ? LstRangeEndKind::EndpMarker
                    : LstRangeEndKind::EndOfChunkMarker;
            evidence.range.has_end = true;
            evidence.range.end_ea = raw.end_marker_ea;
            evidence.range.end_is_exclusive = false;
            const LstDecodeOutcome end_outcome =
                decode_lst_target(image, raw.end_marker_ea);
            if (end_outcome.decoded) {
                const u64 end = static_cast<u64>(raw.end_marker_ea) +
                                end_outcome.pe.instruction_length;
                if (end <= 0xFFFFFFFFull) {
                    evidence.range.end_ea = static_cast<guest_ea>(end);
                    evidence.range.end_is_exclusive = true;
                }
            }
        }

        const LstValidation validation =
            validate_lst_marker(image, raw.ea, instruction_boundaries);
        if (validation.accepted) {
            LstCandidate& candidate = candidates[raw.ea];
            if (candidate.evidence.empty()) {
                candidate.ea = raw.ea;
                candidate.rva = validation.pe.rva;
                candidate.section_index = validation.pe.section_index;
                candidate.section_name = validation.pe.section_name;
                candidate.pe = validation.pe;
            }
            candidate.evidence.push_back(std::move(evidence));
            ++result.accepted_evidence;
        } else {
            LstRejectedMarker rejected;
            rejected.evidence = std::move(evidence);
            rejected.reason = validation.reason;
            rejected.pe = validation.pe;
            result.rejected.push_back(std::move(rejected));
            ++result.rejected_evidence;
        }
    }

    for (auto& [ea, candidate] : candidates) {
        (void)ea;
        int best_rank = -1;
        std::size_t function_start_count = 0;
        std::size_t chunk_count = 0;
        for (const LstEvidence& evidence : candidate.evidence) {
            const int rank = kind_rank(evidence.kind);
            if (rank > best_rank) {
                best_rank = rank;
                candidate.strongest_kind = evidence.kind;
            }
            if (is_function_start(evidence.kind)) {
                ++function_start_count;
            }
            if (is_chunk(evidence.kind)) {
                ++chunk_count;
            }
        }
        if (function_start_count > 0) {
            candidate.disposition = LstEntryDisposition::EntryCandidate;
            candidate.normal_entry_candidate = true;
            candidate.upgrade_requires_peer_evidence = false;
            ++result.entry_candidates;
        } else if (chunk_count > 0) {
            candidate.disposition = LstEntryDisposition::ChunkHint;
            candidate.normal_entry_candidate = false;
            candidate.upgrade_requires_peer_evidence = true;
            ++result.chunk_hints;
        } else {
            candidate.disposition = LstEntryDisposition::BoundaryHint;
            candidate.normal_entry_candidate = false;
            candidate.upgrade_requires_peer_evidence = true;
            ++result.boundary_hints;
        }
        candidate.overlap_conflict =
            function_start_count > 0 && chunk_count > 0;
        candidate.duplicate_function_start = function_start_count > 1;
        if (candidate.overlap_conflict) {
            ++result.overlap_conflicts;
        }
        if (candidate.duplicate_function_start) {
            ++result.duplicate_function_starts;
        }
        for (const LstEvidence& evidence : candidate.evidence) {
            if (evidence.kind == candidate.strongest_kind) {
                candidate.range = evidence.range;
                break;
            }
        }
        std::stable_sort(
            candidate.evidence.begin(), candidate.evidence.end(),
            [](const LstEvidence& a, const LstEvidence& b) {
                if (a.line_no != b.line_no) {
                    return a.line_no < b.line_no;
                }
                return static_cast<u8>(a.kind) < static_cast<u8>(b.kind);
            });
        result.candidates.push_back(std::move(candidate));
    }

    std::stable_sort(
        result.rejected.begin(), result.rejected.end(),
        [](const LstRejectedMarker& a, const LstRejectedMarker& b) {
            if (a.evidence.ea != b.evidence.ea) {
                return a.evidence.ea < b.evidence.ea;
            }
            return a.evidence.line_no < b.evidence.line_no;
        });
    std::stable_sort(
        result.parse_issues.begin(), result.parse_issues.end(),
        [](const LstParseIssue& a, const LstParseIssue& b) {
            return a.line_no < b.line_no;
        });

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::analysis
