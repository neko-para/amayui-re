// Module 03 function extent recovery: deterministic worklist over single
// instruction decoding (review-03-function-extent-design §1.1). See
// function_extent.h for the input/gap/failure contract and invariants.
#include "analysis/function_extent.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "analysis/decode.h"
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

enum class EdgeKind : u8 {
    Fallthrough = 0,
    JccTarget = 1,
    JmpTarget = 2,
    SwitchTarget = 3,
};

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

// True only for an address strictly inside an existing instruction (an exact
// instruction start is not "inside").
bool ea_strictly_inside_span(const std::map<guest_ea, u8>& spans,
                             const guest_ea address) {
    auto it = spans.upper_bound(address);
    if (it == spans.begin()) return false;
    --it;
    if (it->first == address) return false;
    return static_cast<u64>(it->first) + it->second > address;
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

// ---- Switch jump-table recovery helpers ----

constexpr u32 kSectionMemExecute = 0x20000000u;
constexpr u32 kSectionMemRead = 0x40000000u;
constexpr u32 kSectionMemWrite = 0x80000000u;
constexpr u32 kSwitchCaseLimit = 4096;

struct TableSpan {
    int section_index = -1;
    std::size_t offset = 0;
    u64 length = 0;
};

// Resolve a read-only table byte range: raw-backed, readable, same PE section,
// and either executable (a dumped MSVC .text table) or not writable. Writable
// non-executable data sections are rejected fail-closed.
bool table_span(const loader::PeImage& image, const guest_ea address,
                const u64 length, TableSpan* out) {
    if (out == nullptr || length == 0) return false;
    if (address < image.image_base) return false;
    const u64 rva64 = static_cast<u64>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) return false;
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) return false;
    if ((section->characteristics & kSectionMemRead) == 0) return false;
    const bool writable =
        (section->characteristics & kSectionMemWrite) != 0;
    const bool executable =
        (section->characteristics & kSectionMemExecute) != 0;
    if (writable && !executable) return false;
    if (rva64 < section->va) return false;
    const u64 delta = rva64 - section->va;
    const u64 span = std::min<u64>(section->vsize, section->raw_size);
    if (delta >= span) return false;
    if (length > span - delta) return false;
    const u64 offset = static_cast<u64>(section->raw_offset) + delta;
    if (offset > image.bytes.size() ||
        length > image.bytes.size() - offset) {
        return false;
    }
    int section_index = -1;
    for (std::size_t i = 0; i < image.sections.size(); ++i) {
        if (&image.sections[i] == section) {
            section_index = static_cast<int>(i);
            break;
        }
    }
    if (section_index < 0) return false;
    TableSpan result;
    result.section_index = section_index;
    result.offset = static_cast<std::size_t>(offset);
    result.length = length;
    *out = result;
    return true;
}

u32 read_u32_le(const std::vector<u8>& bytes, const std::size_t offset) {
    return static_cast<u32>(bytes[offset]) |
           (static_cast<u32>(bytes[offset + 1]) << 8) |
           (static_cast<u32>(bytes[offset + 2]) << 16) |
           (static_cast<u32>(bytes[offset + 3]) << 24);
}

bool is_value_index_reg(const u8 index) {
    return index == static_cast<u8>(Gpr32::Eax) ||
           index == static_cast<u8>(Gpr32::Ecx) ||
           index == static_cast<u8>(Gpr32::Edx) ||
           index == static_cast<u8>(Gpr32::Ebx) ||
           index == static_cast<u8>(Gpr32::Esi) ||
           index == static_cast<u8>(Gpr32::Edi);
}

bool is_plain_legacy_insn(const DecodedInsn& insn) {
    return insn.legacy_prefix_count == 0 && insn.rep == 0 && !insn.lock &&
           insn.seg_override == SegOverride::None &&
           !insn.operand_size_override && !insn.address_size_override &&
           !insn.has_other_prefix &&
           insn.encoding == InstructionEncoding::Legacy &&
           insn.address_width_bits == 32;
}

// Decode `disp + reg*scale` (the absolute table addressing forms MSVC emits).
bool decode_table_mem(const MemOperand& mem, const u8 scale, u8* reg,
                      guest_ea* base) {
    if (mem.address_width_bits != 32) return false;
    if (!mem.has_disp || mem.disp < 0 ||
        mem.disp > static_cast<std::int64_t>(0xFFFFFFFFull)) {
        return false;
    }
    if (mem.has_base && mem.has_index) return false;
    if (mem.has_base) {
        if (scale != 1) return false;
        if (mem.base.cls != RegClass::Gpr32 ||
            !is_value_index_reg(mem.base.index)) {
            return false;
        }
        *reg = mem.base.index;
    } else if (mem.has_index) {
        if (mem.index.cls != RegClass::Gpr32 ||
            !is_value_index_reg(mem.index.index)) {
            return false;
        }
        const u8 mem_scale = mem.scale == 0 ? 1 : mem.scale;
        if (mem_scale != scale) return false;
        *reg = mem.index.index;
    } else {
        return false;
    }
    *base = static_cast<guest_ea>(mem.disp);
    return true;
}

struct SwitchPattern {
    guest_ea site_ea = 0;
    guest_ea default_ea = 0;
    guest_ea table_ea = 0;
    guest_ea byte_table_ea = 0;
    u8 index_reg = 0;
    u32 count = 0;
    SwitchShape shape = SwitchShape::DirectDword;
};

struct PendingSwitch {
    SwitchPattern pattern;
    SwitchTableFact fact;
    bool used_dominance_proof = false;
};

bool find_unique_pred(const std::map<guest_ea, DecodedInsn>& visited,
                      const guest_ea target, const DecodedInsn** out,
                      bool* is_fallthrough) {
    const DecodedInsn* found = nullptr;
    bool found_fallthrough = false;
    for (const auto& [ea, insn] : visited) {
        if (insn.length == 0) continue;
        bool fallthrough_edge = false;
        bool branch_edge = false;
        if (insn.flow == FlowClass::None || insn.flow == FlowClass::Call ||
            insn.flow == FlowClass::Conditional) {
            const u64 next = static_cast<u64>(ea) + insn.length;
            if (next == target) fallthrough_edge = true;
        }
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            insn.branch == BranchKind::Direct &&
            insn.branch_target.has_value() &&
            *insn.branch_target == target) {
            branch_edge = true;
        }
        if (!fallthrough_edge && !branch_edge) continue;
        if (found != nullptr && found->ea != ea) return false;
        found = &insn;
        found_fallthrough = fallthrough_edge;
    }
    if (found == nullptr) return false;
    *out = found;
    *is_fallthrough = found_fallthrough;
    return true;
}

// Intermediate instructions between the range guard and the indirect jump:
// no call, no conditional/terminal branch, no write to the protected index
// register. A direct unconditional jmp to the next traced instruction is a
// transparent trampoline.
bool safe_switch_intermediate(const DecodedInsn& pred,
                              const DecodedInsn& current,
                              const u8 protected_reg) {
    if ((pred.gpr_write_mask &
         static_cast<u8>(1u << protected_reg)) != 0) {
        return false;
    }
    if (pred.flow == FlowClass::None) return true;
    if (pred.flow == FlowClass::Jump) {
        return pred.branch == BranchKind::Direct &&
               pred.branch_target.has_value() &&
               *pred.branch_target == current.ea;
    }
    return false;
}

bool match_cmp_imm(const DecodedInsn& insn, const u8 reg, u32* count) {
    if (insn.op != Op::Cmp || insn.flow != FlowClass::None ||
        insn.operand_count != 2 || !is_plain_legacy_insn(insn)) {
        return false;
    }
    const Operand& lhs = insn.operands[0];
    const Operand& rhs = insn.operands[1];
    if (lhs.kind != OperandKind::Reg || lhs.reg.cls != RegClass::Gpr32 ||
        lhs.reg.index != reg || lhs.width_bits != 32) {
        return false;
    }
    if (rhs.kind != OperandKind::Imm || rhs.imm > 0xFFFFFFFFull) {
        return false;
    }
    const u32 imm = static_cast<u32>(rhs.imm);
    if (imm == 0xFFFFFFFFu) return false;
    const u64 n = static_cast<u64>(imm) + 1u;
    if (n > kSwitchCaseLimit) return false;
    *count = static_cast<u32>(n);
    return true;
}

bool match_cmp_reg_const(const std::map<guest_ea, DecodedInsn>& visited,
                         const DecodedInsn& insn, const u8 consumed_reg,
                         u32* count) {
    if (insn.op != Op::Cmp || insn.flow != FlowClass::None ||
        insn.operand_count != 2 || !is_plain_legacy_insn(insn)) {
        return false;
    }
    const Operand& lhs = insn.operands[0];
    const Operand& rhs = insn.operands[1];
    if (lhs.kind != OperandKind::Reg || lhs.reg.cls != RegClass::Gpr32 ||
        lhs.reg.index != consumed_reg || lhs.width_bits != 32) {
        return false;
    }
    if (rhs.kind != OperandKind::Reg || rhs.reg.cls != RegClass::Gpr32 ||
        rhs.width_bits != 32 || rhs.reg.index == consumed_reg) {
        return false;
    }
    const u8 bound_reg = rhs.reg.index;
    const u8 bound_mask = static_cast<u8>(1u << bound_reg);
    constexpr u8 kEspIndex = 4;
    constexpr u8 kEspMask = static_cast<u8>(1u << kEspIndex);

    bool looking_for_push = false;
    const DecodedInsn* cur = &insn;
    for (int steps = 0; steps < 16; ++steps) {
        const DecodedInsn* pred = nullptr;
        bool fallthrough = false;
        if (!find_unique_pred(visited, cur->ea, &pred, &fallthrough) ||
            !fallthrough) {
            return false;
        }
        if (pred->flow != FlowClass::None || !is_plain_legacy_insn(*pred)) {
            return false;
        }
        if (looking_for_push) {
            if (pred->op == Op::Push) {
                if (pred->operand_count != 1 ||
                    pred->operands[0].kind != OperandKind::Imm ||
                    pred->operands[0].imm > kSwitchCaseLimit - 1) {
                    return false;
                }
                *count = static_cast<u32>(pred->operands[0].imm) + 1u;
                return true;
            }
            if (pred->op == Op::Pop || (pred->gpr_write_mask & kEspMask) != 0) {
                return false;
            }
            cur = pred;
            continue;
        }
        if ((pred->gpr_write_mask & bound_mask) != 0) {
            if (pred->op == Op::Pop && pred->operand_count == 1 &&
                pred->operands[0].kind == OperandKind::Reg &&
                pred->operands[0].reg.cls == RegClass::Gpr32 &&
                pred->operands[0].reg.index == bound_reg &&
                pred->operands[0].width_bits == 32) {
                looking_for_push = true;
                cur = pred;
                continue;
            }
            if (pred->op == Op::Mov && pred->operand_count == 2 &&
                pred->operands[0].kind == OperandKind::Reg &&
                pred->operands[0].reg.cls == RegClass::Gpr32 &&
                pred->operands[0].reg.index == bound_reg &&
                pred->operands[0].width_bits == 32 &&
                pred->operands[1].kind == OperandKind::Imm &&
                pred->operands[1].imm <= kSwitchCaseLimit - 1) {
                *count = static_cast<u32>(pred->operands[1].imm) + 1u;
                return true;
            }
            if (pred->op == Op::Xor && pred->operand_count == 2 &&
                pred->operands[0].kind == OperandKind::Reg &&
                pred->operands[0].reg.cls == RegClass::Gpr32 &&
                pred->operands[0].reg.index == bound_reg &&
                pred->operands[0].width_bits == 32 &&
                pred->operands[1].kind == OperandKind::Reg &&
                pred->operands[1].reg.cls == RegClass::Gpr32 &&
                pred->operands[1].reg.index == bound_reg &&
                pred->operands[1].width_bits == 32) {
                *count = 1u;
                return true;
            }
            return false;
        }
        cur = pred;
    }
    return false;
}

bool match_ja_guard(const DecodedInsn& insn, guest_ea* default_ea) {
    if (insn.flow != FlowClass::Conditional || insn.op != Op::Jcc ||
        insn.cond != Cond::A || insn.branch != BranchKind::Direct ||
        !insn.branch_target.has_value() || !is_plain_legacy_insn(insn)) {
        return false;
    }
    *default_ea = *insn.branch_target;
    return true;
}

bool match_movzx_byte(const DecodedInsn& insn, const u8 r_new, u8* r_old,
                      guest_ea* byte_table) {
    if (insn.op != Op::Movzx || insn.flow != FlowClass::None ||
        insn.operand_count != 2 || !is_plain_legacy_insn(insn)) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != r_new || dst.width_bits != 32 || !dst.write) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 8 || !src.read) {
        return false;
    }
    const MemOperand& mem = src.mem;
    if (mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return false;
    }
    return decode_table_mem(mem, 1, r_old, byte_table);
}

// Instruction-level CFG over the currently visited extents. It mirrors the
// worklist's own edges plus the accepted switch targets *and* their default
// edges: a dominance proof that omits default edges would be unsound.
using ExtentCfg = std::map<guest_ea, std::vector<guest_ea>>;

ExtentCfg build_extent_cfg(
    const std::map<guest_ea, DecodedInsn>& visited,
    const std::map<guest_ea, PendingSwitch>& pending_switches) {
    ExtentCfg cfg;
    for (const auto& [ea, insn] : visited) {
        std::vector<guest_ea> succ;
        const auto add = [&](const guest_ea target) {
            if (visited.find(target) != visited.end()) {
                succ.push_back(target);
            }
        };
        if (insn.flow == FlowClass::None || insn.flow == FlowClass::Call ||
            insn.flow == FlowClass::Conditional) {
            const u64 next = static_cast<u64>(ea) + insn.length;
            if (next <= 0xFFFFFFFFull) {
                add(static_cast<guest_ea>(next));
            }
        }
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            insn.branch == BranchKind::Direct &&
            insn.branch_target.has_value()) {
            add(*insn.branch_target);
        }
        if (insn.flow == FlowClass::Jump &&
            insn.branch == BranchKind::IndirectMem) {
            const auto pending = pending_switches.find(ea);
            if (pending != pending_switches.end()) {
                add(pending->second.fact.default_ea);
                for (const SwitchCaseFact& row : pending->second.fact.cases) {
                    add(row.target_ea);
                }
            }
        }
        std::sort(succ.begin(), succ.end());
        succ.erase(std::unique(succ.begin(), succ.end()), succ.end());
        cfg.emplace(ea, std::move(succ));
    }
    return cfg;
}

// True when every path from entry to site passes through the guard's
// fallthrough edge guard_branch_ea -> guard_ea. Reachability with only that
// edge removed (vertex dominance is insufficient: a taken branch may jump to
// guard_ea and bypass the fallthrough edge).
bool cfg_edge_dominates(const ExtentCfg& cfg, const guest_ea entry_ea,
                        const guest_ea guard_branch_ea, const guest_ea guard_ea,
                        const guest_ea site_ea) {
    if (cfg.find(entry_ea) == cfg.end()) return false;
    std::set<guest_ea> reached;
    std::vector<guest_ea> work;
    reached.insert(entry_ea);
    work.push_back(entry_ea);
    while (!work.empty()) {
        const guest_ea ea = work.back();
        work.pop_back();
        const auto it = cfg.find(ea);
        if (it == cfg.end()) continue;
        for (const guest_ea next : it->second) {
            if (ea == guard_branch_ea && next == guard_ea) continue;
            if (reached.insert(next).second) {
                work.push_back(next);
            }
        }
    }
    return reached.find(site_ea) == reached.end();
}

// On every guard->site path (stopping at site), the index register is never
// written and no call can clobber it (gpr_write_mask excludes caller-saved
// clobbers, so flow == Call is rejected explicitly).
bool index_invariant_on_guard_paths(
    const ExtentCfg& cfg, const std::map<guest_ea, DecodedInsn>& visited,
    const guest_ea guard_ea, const guest_ea site_ea, const u8 index_reg) {
    ExtentCfg reverse;
    for (const auto& [ea, succ] : cfg) {
        for (const guest_ea next : succ) {
            reverse[next].push_back(ea);
        }
    }
    std::set<guest_ea> can_reach_site;
    std::vector<guest_ea> work;
    can_reach_site.insert(site_ea);
    work.push_back(site_ea);
    while (!work.empty()) {
        const guest_ea ea = work.back();
        work.pop_back();
        const auto it = reverse.find(ea);
        if (it == reverse.end()) continue;
        for (const guest_ea prev : it->second) {
            if (can_reach_site.insert(prev).second) {
                work.push_back(prev);
            }
        }
    }
    if (can_reach_site.find(guard_ea) == can_reach_site.end()) {
        return false;
    }

    std::set<guest_ea> seen;
    seen.insert(guard_ea);
    work.push_back(guard_ea);
    const u8 index_mask = static_cast<u8>(1u << index_reg);
    while (!work.empty()) {
        const guest_ea ea = work.back();
        work.pop_back();
        if (can_reach_site.find(ea) == can_reach_site.end()) continue;
        const auto insn_it = visited.find(ea);
        if (insn_it == visited.end()) return false;
        const DecodedInsn& insn = insn_it->second;
        if ((insn.gpr_write_mask & index_mask) != 0) return false;
        if (insn.flow == FlowClass::Call) return false;
        if (ea == site_ea) continue;
        const auto succ = cfg.find(ea);
        if (succ == cfg.end()) continue;
        for (const guest_ea next : succ->second) {
            if (can_reach_site.find(next) == can_reach_site.end()) continue;
            if (seen.insert(next).second) {
                work.push_back(next);
            }
        }
    }
    return true;
}

// GRD fallback: a `cmp r, bound; ja default` guard whose fallthrough dominates
// the switch site with r invariant on every path to it proves the same count
// and default. Only consulted after the legacy unique-chain trace fails.
bool match_dominating_guard(
    const std::map<guest_ea, DecodedInsn>& visited,
    const std::map<guest_ea, PendingSwitch>& pending_switches,
    const guest_ea entry_ea, const guest_ea site_ea, const u8 index_reg,
    guest_ea* default_out, u32* count_out) {
    const ExtentCfg cfg = build_extent_cfg(visited, pending_switches);
    for (const auto& [guard_ja_ea, guard_insn] : visited) {
        guest_ea default_ea = 0;
        if (!match_ja_guard(guard_insn, &default_ea)) continue;
        const u64 guard64 = static_cast<u64>(guard_ja_ea) + guard_insn.length;
        if (guard64 > 0xFFFFFFFFull) continue;
        const guest_ea guard_ea = static_cast<guest_ea>(guard64);
        if (visited.find(guard_ea) == visited.end()) continue;
        if (default_ea == guard_ea) continue;
        if (!cfg_edge_dominates(cfg, entry_ea, guard_ja_ea, guard_ea,
                                site_ea)) {
            continue;
        }
        if (!index_invariant_on_guard_paths(cfg, visited, guard_ea, site_ea,
                                            index_reg)) {
            continue;
        }
        const DecodedInsn* cmp = nullptr;
        bool cmp_fallthrough = false;
        if (!find_unique_pred(visited, guard_ja_ea, &cmp, &cmp_fallthrough) ||
            !cmp_fallthrough) {
            continue;
        }
        u32 count = 0;
        if (!match_cmp_imm(*cmp, index_reg, &count) &&
            !match_cmp_reg_const(visited, *cmp, index_reg, &count)) {
            continue;
        }
        *default_out = default_ea;
        *count_out = count;
        return true;
    }
    return false;
}

bool extract_switch_pattern(
    const std::map<guest_ea, DecodedInsn>& visited, const guest_ea site_ea,
    const std::map<guest_ea, PendingSwitch>& pending_switches,
    const guest_ea entry_ea, SwitchPattern* out, bool* used_dominance_proof) {
    if (used_dominance_proof != nullptr) *used_dominance_proof = false;
    const auto site_it = visited.find(site_ea);
    if (site_it == visited.end()) return false;
    const DecodedInsn& site = site_it->second;
    if (site.op != Op::Jmp || site.flow != FlowClass::Jump ||
        site.branch != BranchKind::IndirectMem || site.operand_count != 1 ||
        !is_plain_legacy_insn(site)) {
        return false;
    }
    const Operand& operand = site.operands[0];
    if (operand.kind != OperandKind::Mem || operand.width_bits != 32) {
        return false;
    }
    if (operand.mem.segment == SegOverride::Fs ||
        operand.mem.segment == SegOverride::Gs) {
        return false;
    }
    u8 jmp_reg = 0;
    guest_ea table_ea = 0;
    if (!decode_table_mem(operand.mem, 4, &jmp_reg, &table_ea)) {
        return false;
    }

    const auto trace_to_guard =
        [&](const DecodedInsn& start, const u8 consumed_reg,
            guest_ea* default_out, u32* count_out) -> bool {
        const DecodedInsn* cur = &start;
        for (int steps = 0; steps < 1024; ++steps) {
            const DecodedInsn* pred = nullptr;
            bool fallthrough = false;
            if (!find_unique_pred(visited, cur->ea, &pred, &fallthrough)) {
                return false;
            }
            if (pred->flow == FlowClass::Conditional) {
                guest_ea default_ea = 0;
                if (!fallthrough || !match_ja_guard(*pred, &default_ea)) {
                    return false;
                }
                const DecodedInsn* cmp = nullptr;
                bool cmp_fallthrough = false;
                if (!find_unique_pred(visited, pred->ea, &cmp,
                                      &cmp_fallthrough) ||
                    !cmp_fallthrough) {
                    return false;
                }
                if (!match_cmp_imm(*cmp, consumed_reg, count_out) &&
                    !match_cmp_reg_const(visited, *cmp, consumed_reg,
                                         count_out)) {
                    return false;
                }
                *default_out = default_ea;
                return true;
            }
            if (!safe_switch_intermediate(*pred, *cur, consumed_reg)) {
                return false;
            }
            cur = pred;
        }
        return false;
    };

    // ByteMappedDword: locate `movzx r_new, byte [byte_table + r_old]`, then
    // trace the original index register back to its `cmp; ja` range guard.
    {
        const DecodedInsn* cur = &site;
        for (int steps = 0; steps < 1024; ++steps) {
            const DecodedInsn* pred = nullptr;
            bool fallthrough = false;
            if (!find_unique_pred(visited, cur->ea, &pred, &fallthrough)) {
                break;
            }
            u8 r_old = 0;
            guest_ea byte_table = 0;
            if (match_movzx_byte(*pred, jmp_reg, &r_old, &byte_table)) {
                SwitchPattern pattern;
                pattern.site_ea = site.ea;
                pattern.table_ea = table_ea;
                pattern.byte_table_ea = byte_table;
                pattern.index_reg = jmp_reg;
                pattern.shape = SwitchShape::ByteMappedDword;
                if (trace_to_guard(*pred, r_old, &pattern.default_ea,
                                   &pattern.count)) {
                    *out = pattern;
                    return true;
                }
                break;
            }
            if (!safe_switch_intermediate(*pred, *cur, jmp_reg)) break;
            cur = pred;
        }
    }

    // DirectDword: trace the jump's index register directly back to `cmp; ja`.
    {
        guest_ea default_ea = 0;
        u32 count = 0;
        if (trace_to_guard(site, jmp_reg, &default_ea, &count)) {
            SwitchPattern pattern;
            pattern.site_ea = site.ea;
            pattern.default_ea = default_ea;
            pattern.table_ea = table_ea;
            pattern.index_reg = jmp_reg;
            pattern.count = count;
            pattern.shape = SwitchShape::DirectDword;
            *out = pattern;
            return true;
        }
        if (match_dominating_guard(visited, pending_switches, entry_ea,
                                   site.ea, jmp_reg, &default_ea, &count)) {
            SwitchPattern pattern;
            pattern.site_ea = site.ea;
            pattern.default_ea = default_ea;
            pattern.table_ea = table_ea;
            pattern.index_reg = jmp_reg;
            pattern.count = count;
            pattern.shape = SwitchShape::DirectDword;
            *out = pattern;
            if (used_dominance_proof != nullptr) *used_dominance_proof = true;
            return true;
        }
    }
    return false;
}

bool valid_switch_target(const loader::PeImage& image,
                         const guest_ea entry_ea,
                         const std::vector<guest_ea>& others,
                         const guest_ea target) {
    if (target < entry_ea) return false;
    if (in_other_entries(others, target)) return false;
    return executable_region(image, target).valid;
}

bool build_switch_fact(const loader::PeImage& image, const guest_ea entry_ea,
                       const std::vector<guest_ea>& others,
                       const SwitchPattern& pattern,
                       SwitchTableFact* out) {
    if (out == nullptr || pattern.count == 0 ||
        pattern.count > kSwitchCaseLimit ||
        !valid_switch_target(image, entry_ea, others, pattern.default_ea)) {
        return false;
    }
    SwitchTableFact fact;
    fact.site_ea = pattern.site_ea;
    fact.default_ea = pattern.default_ea;
    fact.table_ea = pattern.table_ea;
    fact.byte_table_ea = pattern.byte_table_ea;
    fact.index_reg = pattern.index_reg;
    fact.shape = pattern.shape;
    if (pattern.shape == SwitchShape::DirectDword) {
        TableSpan table;
        const u64 bytes = static_cast<u64>(pattern.count) * 4u;
        if (!table_span(image, pattern.table_ea, bytes, &table)) {
            return false;
        }
        for (u32 i = 0; i < pattern.count; ++i) {
            const u32 target = read_u32_le(
                image.bytes, table.offset + static_cast<std::size_t>(i) * 4u);
            if (!valid_switch_target(image, entry_ea, others, target)) {
                return false;
            }
            fact.cases.push_back(SwitchCaseFact{i, target});
        }
    } else if (pattern.shape == SwitchShape::ByteMappedDword) {
        TableSpan bytes_table;
        if (!table_span(image, pattern.byte_table_ea, pattern.count,
                        &bytes_table)) {
            return false;
        }
        std::set<u32> used;
        for (u32 i = 0; i < pattern.count; ++i) {
            used.insert(image.bytes[bytes_table.offset + i]);
        }
        for (const u32 v : used) {
            const u64 cell64 =
                static_cast<u64>(pattern.table_ea) + 4ull * v;
            if (cell64 > 0xFFFFFFFFull) return false;
            TableSpan cell;
            if (!table_span(image, static_cast<guest_ea>(cell64), 4, &cell) ||
                cell.section_index != bytes_table.section_index) {
                return false;
            }
            const u32 target = read_u32_le(image.bytes, cell.offset);
            if (!valid_switch_target(image, entry_ea, others, target)) {
                return false;
            }
            fact.cases.push_back(SwitchCaseFact{v, target});
        }
        if (fact.cases.empty()) return false;
    } else {
        return false;
    }
    *out = std::move(fact);
    return true;
}

bool validate_switch_candidate(
    const loader::PeImage& image, const guest_ea entry_ea,
    const std::vector<guest_ea>& others,
    const std::map<guest_ea, DecodedInsn>& visited,
    const std::map<guest_ea, u8>& spans,
    const PendingSwitch& pending) {
    const SwitchPattern& recheck = pending.pattern;
    const SwitchTableFact& fact = pending.fact;
    if (fact.shape == SwitchShape::DirectDword) {
        const u64 bytes = static_cast<u64>(recheck.count) * 4u;
        if (overlaps_spans(spans, fact.table_ea, bytes)) return false;
    } else if (fact.shape == SwitchShape::ByteMappedDword) {
        if (overlaps_spans(spans, fact.byte_table_ea, recheck.count)) {
            return false;
        }
        for (const SwitchCaseFact& row : fact.cases) {
            const u64 cell64 =
                static_cast<u64>(fact.table_ea) + 4ull * row.index;
            if (cell64 > 0xFFFFFFFFull ||
                overlaps_spans(spans, static_cast<guest_ea>(cell64), 4)) {
                return false;
            }
        }
    } else {
        return false;
    }
    if (ea_strictly_inside_span(spans, fact.default_ea) ||
        visited.find(fact.default_ea) == visited.end()) {
        return false;
    }
    for (const SwitchCaseFact& row : fact.cases) {
        if (row.target_ea < entry_ea ||
            in_other_entries(others, row.target_ea) ||
            ea_strictly_inside_span(spans, row.target_ea) ||
            visited.find(row.target_ea) == visited.end() ||
            !executable_region(image, row.target_ea).valid) {
            return false;
        }
    }
    return true;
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

    std::set<guest_ea> banned_switch_sites;
    FunctionExtent result;
    for (int attempt = 0;; ++attempt) {
    if (attempt > 256) {
        return fail(error, "switch jump-table recovery did not stabilize");
    }
    std::map<guest_ea, DecodedInsn> visited;
    std::map<guest_ea, u8> spans;  // start EA -> instruction length
    std::vector<FunctionTailTarget> tails;
    std::vector<FunctionExtentGap> gaps;
    std::map<guest_ea, PendingSwitch> pending_switches;
    std::vector<std::pair<guest_ea, u64>> switch_table_ranges;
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
                auto in_switch_table = [&](u64 ea) {
                    for (const auto& [begin, length] : switch_table_ranges) {
                        if (ea >= static_cast<u64>(begin) &&
                            ea < static_cast<u64>(begin) + length) {
                            return true;
                        }
                    }
                    return false;
                };
                bool lands_in_table = in_switch_table(fallthrough_ea);
                if (!lands_in_table && next.valid && next.available > 0 &&
                    !switch_table_ranges.empty()) {
                    // Release CRT noreturn calls may be followed by short
                    // alignment padding (8B FF / 90 / 66 90 / CC, up to 4
                    // bytes) right before a switch jump table. Stop fallthrough
                    // only when skipping that padding lands in a known table.
                    size_t skipped = 0;
                    while (skipped < 4 && skipped < next.available) {
                        const u8 b = image.bytes[next.offset + skipped];
                        if (b == 0x90u || b == 0xCCu) {
                            skipped += 1;
                        } else if (skipped + 1 < next.available &&
                                   skipped + 2 <= 4 &&
                                   ((b == 0x8Bu &&
                                     image.bytes[next.offset + skipped + 1] ==
                                         0xFFu) ||
                                    (b == 0x66u &&
                                     image.bytes[next.offset + skipped + 1] ==
                                         0x90u))) {
                            skipped += 2;
                        } else {
                            break;
                        }
                        if (in_switch_table(static_cast<u64>(fallthrough_ea) +
                                            skipped)) {
                            lands_in_table = true;
                            break;
                        }
                    }
                }
                if (lands_in_table) break;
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
                    bool accepted = false;
                    if (insn.branch == BranchKind::IndirectMem &&
                        banned_switch_sites.find(target) ==
                            banned_switch_sites.end()) {
                        SwitchPattern pattern;
                        PendingSwitch candidate;
                        bool used_dominance_proof = false;
                        if (extract_switch_pattern(
                                visited, target, pending_switches, entry_ea,
                                &pattern, &used_dominance_proof) &&
                            build_switch_fact(image, entry_ea, others, pattern,
                                              &candidate.fact)) {
                            candidate.pattern = pattern;
                            candidate.used_dominance_proof =
                                used_dominance_proof;
                            for (const SwitchCaseFact& row :
                                 candidate.fact.cases) {
                                pending.insert(PendingEdge{
                                    row.target_ea, target,
                                    EdgeKind::SwitchTarget});
                            }
                            pending_switches.emplace(
                                target, std::move(candidate));
                            const PendingSwitch& stored =
                                pending_switches.at(target);
                            if (stored.fact.shape ==
                                SwitchShape::DirectDword) {
                                switch_table_ranges.emplace_back(
                                    stored.fact.table_ea,
                                    static_cast<u64>(
                                        stored.pattern.count) *
                                        4u);
                            } else {
                                switch_table_ranges.emplace_back(
                                    stored.fact.byte_table_ea,
                                    stored.pattern.count);
                                for (const SwitchCaseFact& row :
                                     stored.fact.cases) {
                                    switch_table_ranges.emplace_back(
                                        static_cast<guest_ea>(
                                            static_cast<u64>(
                                                stored.fact.table_ea) +
                                            4ull * row.index),
                                        4u);
                                }
                            }
                            accepted = true;
                        }
                    }
                    if (!accepted) {
                        add_gap(gaps, FunctionExtentGapKind::IndirectJmp,
                                target, 0,
                                "near jmp with indirect-memory or missing "
                                "target at " +
                                    hex_ea(target));
                    }
                }
                break;
            case FlowClass::None:
                push_fallthrough();
                break;
        }
    }

    // Switch facts are accepted only at a stable point: every target must be a
    // decoded instruction start, no target may lie inside an instruction, and
    // no table byte may overlap recovered code. Any violation rejects the whole
    // site atomically (retry with that site forced back to IndirectJmp).
    {
        std::set<guest_ea> invalid_sites;
        for (const auto& [site, candidate] : pending_switches) {
            bool valid = validate_switch_candidate(image, entry_ea, others,
                                                   visited, spans, candidate);
            if (valid && candidate.used_dominance_proof) {
                guest_ea default_ea = 0;
                u32 count = 0;
                valid = candidate.pattern.shape == SwitchShape::DirectDword &&
                        match_dominating_guard(
                            visited, pending_switches, entry_ea, site,
                            candidate.pattern.index_reg, &default_ea, &count) &&
                        default_ea == candidate.pattern.default_ea &&
                        count == candidate.pattern.count;
            }
            if (!valid) {
                invalid_sites.insert(site);
            }
        }
        if (!invalid_sites.empty()) {
            banned_switch_sites.insert(invalid_sites.begin(),
                                       invalid_sites.end());
            continue;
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
    result.switch_tables.clear();
    for (const auto& [site, candidate] : pending_switches) {
        (void)site;
        result.switch_tables.push_back(candidate.fact);
    }
    result.complete = result.gaps.empty();

    *out = std::move(result);
    if (error != nullptr) {
        error->clear();
    }
    return true;
    }
}

}  // namespace age::engine::codegen
