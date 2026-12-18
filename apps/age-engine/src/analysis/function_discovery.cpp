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
#include <span>
#include <string>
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

}  // namespace age::engine::analysis
