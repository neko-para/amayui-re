// Module 03 function extent recovery: deterministic worklist over single
// instruction decoding (review-03-function-extent-design §1.1). See
// function_extent.h for the input/gap/failure contract and invariants.
#include "codegen/function_extent.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "loader/pe_image.h"

namespace age::engine::codegen {
namespace {

std::string hex_ea(const guest_ea value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

// Executable + raw-backed region starting at `address`, with the available
// decode bytes clamped to min(vsize, raw_size) within the section and to the
// in-memory PE bytes. Never crosses a section boundary.
struct Region {
    std::size_t offset = 0;
    std::size_t available = 0;
    bool valid = false;
};

Region executable_region(const loader::PeImage& image,
                         const guest_ea address) {
    if (address < image.image_base) {
        return {};
    }
    const u64 rva64 = static_cast<u64>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) {
        return {};
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return {};
    }
    const u64 delta = rva64 - section->va;
    if (delta >= section->raw_size) {
        return {};
    }
    const u64 span = std::min<u64>(section->vsize, section->raw_size);
    if (delta >= span) {
        return {};
    }
    const u64 offset = static_cast<u64>(section->raw_offset) + delta;
    if (offset >= image.bytes.size()) {
        return {};
    }
    u64 available = span - delta;
    available = std::min<u64>(available, image.bytes.size() - offset);
    if (available == 0) {
        return {};
    }
    Region region;
    region.offset = static_cast<std::size_t>(offset);
    region.available = static_cast<std::size_t>(available);
    region.valid = true;
    return region;
}

bool in_any_window(const std::vector<FunctionExtentWindow>& windows,
                   const guest_ea address) {
    for (const FunctionExtentWindow& window : windows) {
        if (window.begin > address) {
            break;  // sorted by begin
        }
        if (address < window.end) {
            return true;
        }
    }
    return false;
}

bool in_other_entries(const std::vector<guest_ea>& others,
                      const guest_ea address) {
    return std::binary_search(others.begin(), others.end(), address);
}

enum class EdgeKind : u8 { Fallthrough = 0, JccTarget = 1, JmpTarget = 2 };

struct PendingEdge {
    guest_ea target_ea = 0;
    guest_ea site_ea = 0;
    EdgeKind kind = EdgeKind::Fallthrough;

    bool operator<(const PendingEdge& other) const {
        if (target_ea != other.target_ea) {
            return target_ea < other.target_ea;
        }
        if (site_ea != other.site_ea) {
            return site_ea < other.site_ea;
        }
        return static_cast<unsigned>(kind) <
               static_cast<unsigned>(other.kind);
    }
};

// Visited instructions are stored as disjoint [start, start+len) spans.
bool overlaps_spans(const std::map<guest_ea, u8>& spans, const guest_ea start,
                    const u64 length) {
    if (length == 0) {
        return false;
    }
    const u64 begin = start;
    const u64 end = begin + length;
    auto it = spans.upper_bound(start);
    if (it != spans.begin()) {
        const auto previous = std::prev(it);
        const u64 previous_end =
            static_cast<u64>(previous->first) + previous->second;
        if (previous_end > begin) {
            return true;
        }
    }
    if (it != spans.end() && static_cast<u64>(it->first) < end) {
        return true;
    }
    return false;
}

bool ea_inside_span(const std::map<guest_ea, u8>& spans, const guest_ea address) {
    auto it = spans.upper_bound(address);
    if (it == spans.begin()) {
        return false;
    }
    const auto previous = std::prev(it);
    return static_cast<u64>(previous->first) + previous->second > address;
}

void add_gap(std::vector<FunctionExtentGap>& gaps,
             const FunctionExtentGapKind kind, const guest_ea site,
             const guest_ea target, std::string detail) {
    FunctionExtentGap gap;
    gap.kind = kind;
    gap.site_ea = site;
    gap.target_ea = target;
    gap.detail = std::move(detail);
    gaps.push_back(std::move(gap));
}

}  // namespace

bool recover_function_extent(const loader::PeImage& image, const ModuleId module,
                             const guest_ea entry_ea,
                             const FunctionExtentInputs& inputs,
                             FunctionExtent* out, std::string* error) {
    if (out == nullptr) {
        return fail(error, "out is null");
    }
    if (entry_ea == 0) {
        return fail(error, "entry_ea is 0");
    }

    // Input normalization: windows validated and sorted; entry must not lie in
    // a non-normal window. Overlapping windows are kept (membership only).
    std::vector<FunctionExtentWindow> windows(inputs.non_normal_windows.begin(),
                                              inputs.non_normal_windows.end());
    for (const FunctionExtentWindow& window : windows) {
        if (window.begin >= window.end) {
            return fail(error, "non-normal window [" + hex_ea(window.begin) +
                                   ", " + hex_ea(window.end) +
                                   ") has begin >= end");
        }
    }
    std::sort(windows.begin(), windows.end(),
              [](const FunctionExtentWindow& a, const FunctionExtentWindow& b) {
                  if (a.begin != b.begin) {
                      return a.begin < b.begin;
                  }
                  return a.end < b.end;
              });
    if (in_any_window(windows, entry_ea)) {
        return fail(error, "entry " + hex_ea(entry_ea) +
                               " lies inside a non-normal window");
    }

    const Region entry_region = executable_region(image, entry_ea);
    if (!entry_region.valid) {
        return fail(error, "entry " + hex_ea(entry_ea) +
                               " is not in an executable raw-backed PE section");
    }

    std::vector<guest_ea> others(inputs.other_function_entries.begin(),
                                 inputs.other_function_entries.end());
    others.erase(std::remove(others.begin(), others.end(), entry_ea),
                 others.end());
    std::sort(others.begin(), others.end());
    others.erase(std::unique(others.begin(), others.end()), others.end());

    std::map<guest_ea, DecodedInsn> visited;
    std::map<guest_ea, u8> spans;  // start EA -> instruction length
    std::vector<FunctionTailTarget> tails;
    std::vector<FunctionExtentGap> gaps;
    // Target -> index of its DecodeFailed/OverlappingInstruction gap. A target
    // is decoded once; later edges keep the smallest incoming site in that gap.
    std::map<guest_ea, std::size_t> decode_gap_index;
    std::set<PendingEdge> pending;
    pending.insert(PendingEdge{entry_ea, entry_ea, EdgeKind::Fallthrough});

    while (!pending.empty()) {
        const PendingEdge edge = *pending.begin();
        pending.erase(pending.begin());
        const guest_ea target = edge.target_ea;
        const guest_ea site = edge.site_ea;

        if (visited.find(target) != visited.end()) {
            continue;  // loop / merge
        }
        const auto failed = decode_gap_index.find(target);
        if (failed != decode_gap_index.end()) {
            FunctionExtentGap& gap = gaps[failed->second];
            if (site < gap.site_ea) {
                gap.site_ea = site;
            }
            continue;
        }

        if (in_any_window(windows, target)) {
            add_gap(gaps, FunctionExtentGapKind::EdgeIntoNonNormalWindow, site,
                    target, "edge from " + hex_ea(site) + " to " +
                                hex_ea(target) + " enters a non-normal window");
            continue;
        }

        const Region region = executable_region(image, target);
        const bool branch_edge = edge.kind != EdgeKind::Fallthrough;
        if (!region.valid) {
            if (branch_edge) {
                add_gap(gaps, FunctionExtentGapKind::TargetNotExecutable, site,
                        target, "branch target " + hex_ea(target) +
                                    " is not in an executable raw-backed section");
            } else {
                add_gap(gaps, FunctionExtentGapKind::FallthroughNotExecutable,
                        site, target, "fallthrough " + hex_ea(target) +
                                          " is not in an executable raw-backed "
                                          "section");
            }
            continue;
        }

        if (target != entry_ea && in_other_entries(others, target)) {
            if (edge.kind == EdgeKind::JmpTarget) {
                if (ea_inside_span(spans, target)) {
                    add_gap(gaps,
                            FunctionExtentGapKind::OverlappingInstruction, site,
                            target, "tail target " + hex_ea(target) +
                                        " overlaps an already-decoded instruction");
                } else {
                    tails.push_back(FunctionTailTarget{site, target});
                }
            } else if (edge.kind == EdgeKind::JccTarget) {
                add_gap(gaps,
                        FunctionExtentGapKind::ConditionalBranchToOtherFunction,
                        site, target, "jcc at " + hex_ea(site) +
                                          " targets other function entry " +
                                          hex_ea(target));
            } else {
                add_gap(gaps, FunctionExtentGapKind::FallthroughIntoOtherFunction,
                        site, target, "fallthrough " + hex_ea(site) +
                                          " enters other function entry " +
                                          hex_ea(target));
            }
            continue;
        }

        if (target < entry_ea) {
            if (edge.kind == EdgeKind::JmpTarget) {
                // A direct jmp to lower executable code is a tail target (a
                // shared/compiler chunk or a tail-called function). It is
                // evidence, not a range of this function; the ownership layer
                // decides whether it is another entry.
                tails.push_back(FunctionTailTarget{site, target});
                continue;
            }
            add_gap(gaps, FunctionExtentGapKind::TargetBeforeEntry, site,
                    target, "edge from " + hex_ea(site) + " targets " +
                                hex_ea(target) + " below entry " +
                                hex_ea(entry_ea));
            continue;
        }

        // A target strictly inside an already-decoded instruction is an overlap
        // even before decoding; fail closed instead of decoding interior bytes.
        if (ea_inside_span(spans, target)) {
            add_gap(gaps, FunctionExtentGapKind::OverlappingInstruction, site,
                    target, "target " + hex_ea(target) +
                                " lies inside an already-decoded instruction");
            decode_gap_index[target] = gaps.size() - 1;
            continue;
        }

        const auto decoded = decode_instruction(
            std::span<const u8>(image.bytes.data() + region.offset,
                                region.available),
            target);
        if (!decoded.ok()) {
            if (target == entry_ea) {
                const std::string reason =
                    decoded.error ? decoded.error->reason : "decode failed";
                return fail(error,
                            "entry " + hex_ea(entry_ea) + " failed to decode: " +
                                reason);
            }
            add_gap(gaps, FunctionExtentGapKind::DecodeFailed, site, target,
                    "decode failed at " + hex_ea(target) +
                        (decoded.error ? ": " + decoded.error->reason : ""));
            decode_gap_index[target] = gaps.size() - 1;
            continue;
        }

        const DecodedInsn& insn = *decoded.insn;
        if (overlaps_spans(spans, target, insn.length)) {
            add_gap(gaps, FunctionExtentGapKind::OverlappingInstruction, site,
                    target, "instruction at " + hex_ea(target) +
                                " overlaps an already-decoded instruction");
            decode_gap_index[target] = gaps.size() - 1;
            continue;
        }

        visited.emplace(target, insn);
        spans.emplace(target, insn.length);

        const u64 next64 = static_cast<u64>(target) + insn.length;
        auto push_fallthrough = [&]() {
            if (next64 > 0xFFFFFFFFull) {
                add_gap(gaps, FunctionExtentGapKind::FallthroughNotExecutable,
                        target, static_cast<guest_ea>(next64 & 0xFFFFFFFFull),
                        "fallthrough wraps past the 32-bit address space");
                return;
            }
            pending.insert(PendingEdge{static_cast<guest_ea>(next64), target,
                                       EdgeKind::Fallthrough});
        };

        switch (insn.flow) {
            case FlowClass::Unsupported:
                add_gap(gaps, FunctionExtentGapKind::UnsupportedControlFlow,
                        target, 0, "unsupported control flow '" + insn.mnemonic +
                                       "' at " + hex_ea(target));
                break;
            case FlowClass::Return:
                break;
            case FlowClass::Trap:
                // int3 is a noreturn terminal trap: no fallthrough edge.
                break;
            case FlowClass::Call: {
                // Near call (direct or indirect): only the fallthrough is a
                // normal successor; the call target is not extent's business.
                // WORKAROUND: release CRT noreturn calls are followed by int3
                // padding. Stop at the call instead of following padding into
                // an UnsupportedControlFlow gap.
                const guest_ea fallthrough_ea =
                    target + static_cast<guest_ea>(insn.length);
                const Region next = executable_region(image, fallthrough_ea);
                if (next.valid && next.available > 0 &&
                    image.bytes[next.offset] == 0xCCu) {
                    break;
                }
                push_fallthrough();
                break;
            }
            case FlowClass::Conditional:
                if (insn.branch == BranchKind::Direct &&
                    insn.branch_target.has_value()) {
                    pending.insert(PendingEdge{*insn.branch_target, target,
                                               EdgeKind::JccTarget});
                } else {
                    // Defensive: a normalized jcc should always have a direct
                    // target. Fail closed rather than silently dropping the edge.
                    add_gap(gaps,
                            FunctionExtentGapKind::UnsupportedControlFlow,
                            target, 0, "conditional branch without a direct "
                                       "target at " + hex_ea(target));
                }
                // A failed target edge does not cut the fallthrough edge.
                push_fallthrough();
                break;
            case FlowClass::Jump:
                if (insn.branch == BranchKind::Direct &&
                    insn.branch_target.has_value()) {
                    pending.insert(PendingEdge{*insn.branch_target, target,
                                               EdgeKind::JmpTarget});
                } else if (insn.branch == BranchKind::IndirectReg) {
                    // Indirect-register tail jump (virtual dispatch): the
                    // target is dynamic, so the block is a terminal without an
                    // in-function successor. Indirect-memory jumps (switch
                    // tables) remain an unsupported gap.
                } else {
                    add_gap(gaps, FunctionExtentGapKind::IndirectJmp, target, 0,
                            "near jmp with indirect-memory or missing target at " +
                                hex_ea(target));
                }
                break;
            case FlowClass::None:
                push_fallthrough();
                break;
        }
    }

    // Post-pass: a tail target is recorded when its direct jmp is processed,
    // but an instruction decoded later (e.g. via a high-address back edge) can
    // still span across that target. Re-check every tail against the final
    // spans; a crossed tail is removed and becomes an OverlappingInstruction
    // gap (site = the tail's jmp EA, target = the tail target).
    std::vector<FunctionTailTarget> checked_tails;
    checked_tails.reserve(tails.size());
    for (const FunctionTailTarget& tail : tails) {
        if (ea_inside_span(spans, tail.target_ea)) {
            add_gap(gaps, FunctionExtentGapKind::OverlappingInstruction,
                    tail.site_ea, tail.target_ea,
                    "tail target " + hex_ea(tail.target_ea) +
                        " is crossed by an instruction in the recovered ranges");
        } else {
            checked_tails.push_back(tail);
        }
    }
    tails = std::move(checked_tails);

    // Build ranges from visited instructions in ascending EA order; merge only
    // directly adjacent instructions (never across holes).
    FunctionExtent result;
    result.entry_ea = entry_ea;
    result.module = module;
    for (const auto& [address, insn] : visited) {
        const guest_ea end =
            static_cast<guest_ea>(static_cast<u64>(address) + insn.length);
        if (!result.normal_ranges.empty() &&
            result.normal_ranges.back().end == address) {
            result.normal_ranges.back().end = end;
        } else {
            abi::CodeRange range;
            range.begin = address;
            range.end = end;
            range.module = module;
            range.role = abi::RangeRole::NormalBody;
            result.normal_ranges.push_back(range);
        }
    }

    std::sort(tails.begin(), tails.end(),
              [](const FunctionTailTarget& a, const FunctionTailTarget& b) {
                  if (a.site_ea != b.site_ea) {
                      return a.site_ea < b.site_ea;
                  }
                  return a.target_ea < b.target_ea;
              });
    tails.erase(std::unique(tails.begin(), tails.end(),
                            [](const FunctionTailTarget& a,
                               const FunctionTailTarget& b) {
                                return a.site_ea == b.site_ea &&
                                       a.target_ea == b.target_ea;
                            }),
                tails.end());

    std::sort(gaps.begin(), gaps.end(),
              [](const FunctionExtentGap& a, const FunctionExtentGap& b) {
                  if (a.site_ea != b.site_ea) {
                      return a.site_ea < b.site_ea;
                  }
                  if (a.target_ea != b.target_ea) {
                      return a.target_ea < b.target_ea;
                  }
                  return static_cast<unsigned>(a.kind) <
                         static_cast<unsigned>(b.kind);
              });
    gaps.erase(std::unique(gaps.begin(), gaps.end(),
                           [](const FunctionExtentGap& a,
                              const FunctionExtentGap& b) {
                               return a.site_ea == b.site_ea &&
                                      a.target_ea == b.target_ea &&
                                      a.kind == b.kind;
                           }),
               gaps.end());

    result.tail_targets = std::move(tails);
    result.gaps = std::move(gaps);
    result.reachable_instructions = visited.size();
    result.complete = result.gaps.empty();

    *out = std::move(result);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

}  // namespace age::engine::codegen
