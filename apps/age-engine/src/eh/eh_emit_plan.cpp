#include "eh/eh_emit_plan.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "codegen/decode.h"

namespace age::engine::eh {

namespace {

namespace codegen = age::engine::codegen;

constexpr std::size_t kPrologueScanLimit = 256;

std::string hex_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%X",
                  static_cast<unsigned>(ea));
    return std::string(buffer);
}

void finish_diagnostics(std::vector<std::string>* diagnostics) {
    std::sort(diagnostics->begin(), diagnostics->end());
    diagnostics->erase(std::unique(diagnostics->begin(), diagnostics->end()),
                       diagnostics->end());
}

// Run the common diagnostic finish step on every return path of a per-plan
// builder, including early incomplete returns (design §2.6: sorted and
// deduplicated). Hard-error returns still propagate false; callers clear the
// partial output.
struct DiagnosticsFinisher {
    std::vector<std::string>* diagnostics = nullptr;
    ~DiagnosticsFinisher() {
        if (diagnostics != nullptr) {
            finish_diagnostics(diagnostics);
        }
    }
};

// ---------------------------------------------------------------------------
// PE code region / narrow linear decode (same discipline as 06-M1c-2).
// ---------------------------------------------------------------------------

struct CodeRegion {
    std::size_t offset = 0;
    std::size_t available = 0;
    bool valid = false;
};

CodeRegion executable_region(const loader::PeImage& image,
                             guest_ea address) {
    if (address < image.image_base) {
        return {};
    }
    const std::uint64_t rva64 =
        static_cast<std::uint64_t>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) {
        return {};
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return {};
    }
    const std::uint64_t delta = rva64 - section->va;
    if (delta >= section->raw_size) {
        return {};
    }
    const std::uint64_t span =
        std::min<std::uint64_t>(section->vsize, section->raw_size);
    if (delta >= span) {
        return {};
    }
    const std::uint64_t offset =
        static_cast<std::uint64_t>(section->raw_offset) + delta;
    if (offset >= image.bytes.size()) {
        return {};
    }
    std::uint64_t available = span - delta;
    available =
        std::min<std::uint64_t>(available, image.bytes.size() - offset);
    if (available == 0) {
        return {};
    }
    CodeRegion region;
    region.offset = static_cast<std::size_t>(offset);
    region.available = static_cast<std::size_t>(available);
    region.valid = true;
    return region;
}

const loader::PeSection* section_for_ea(const loader::PeImage& image,
                                        guest_ea address) {
    if (address < image.image_base) {
        return nullptr;
    }
    const std::uint64_t rva64 =
        static_cast<std::uint64_t>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) {
        return nullptr;
    }
    return image.section_of_rva(static_cast<u32>(rva64));
}

enum class DecodeStatus { Ok, NotExecutable, Failed };

DecodeStatus decode_at(const loader::PeImage& image, guest_ea ea,
                       guest_ea limit_end, codegen::DecodedInsn* out,
                       std::string* detail) {
    const CodeRegion region = executable_region(image, ea);
    if (!region.valid) {
        if (detail != nullptr) {
            *detail = "not executable/raw-backed";
        }
        return DecodeStatus::NotExecutable;
    }
    std::size_t available = region.available;
    if (limit_end != 0) {
        if (limit_end <= ea) {
            if (detail != nullptr) {
                *detail = "limit end <= ea";
            }
            return DecodeStatus::Failed;
        }
        const std::uint64_t limit =
            static_cast<std::uint64_t>(limit_end) - ea;
        available = static_cast<std::size_t>(
            std::min<std::uint64_t>(available, limit));
    }
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(image.bytes.data() + region.offset, available),
        ea);
    if (!decoded.ok()) {
        if (detail != nullptr) {
            *detail = "decode failed";
            if (decoded.error.has_value() && !decoded.error->reason.empty()) {
                *detail += ": " + decoded.error->reason;
            }
        }
        return DecodeStatus::Failed;
    }
    if (decoded.insn->length == 0 || decoded.insn->length > available) {
        if (detail != nullptr) {
            *detail = "decoded length exceeds available bytes";
        }
        return DecodeStatus::Failed;
    }
    *out = *decoded.insn;
    return DecodeStatus::Ok;
}

// ---------------------------------------------------------------------------
// Register / operand helpers.
// ---------------------------------------------------------------------------

bool reg_to_gpr32(const codegen::Reg& reg, u8* out) {
    switch (reg.cls) {
        case codegen::RegClass::Gpr32:
            if (reg.index < 8) {
                *out = reg.index;
                return true;
            }
            break;
        case codegen::RegClass::Gpr16:
            if (reg.index < 8) {
                *out = reg.index;
                return true;
            }
            break;
        case codegen::RegClass::Gpr8:
            if (reg.index < 8) {
                *out = reg.index & 3u;
                return true;
            }
            break;
        default:
            break;
    }
    return false;
}

void mark_written_gpr32(const codegen::DecodedInsn& insn,
                        std::array<bool, 8>* written) {
    written->fill(false);
    auto mark = [written](u8 gpr) { (*written)[gpr] = true; };
    auto mark_operand = [&mark](const codegen::Operand& op) {
        u8 gpr = 0;
        if (op.kind == codegen::OperandKind::Reg &&
            reg_to_gpr32(op.reg, &gpr)) {
            mark(gpr);
        }
    };
    switch (insn.op) {
        case codegen::Op::Unclassified:
            written->fill(true);
            return;
        case codegen::Op::Call:
            mark(0);
            mark(1);
            mark(2);
            return;
        case codegen::Op::Div:
        case codegen::Op::Idv:
        case codegen::Op::Mul:
            mark(0);
            mark(2);
            return;
        case codegen::Op::Stosd:
            mark(1);
            mark(7);
            return;
        case codegen::Op::Cdq:
            mark(2);
            return;
        case codegen::Op::Push:
            mark(4);
            return;
        case codegen::Op::Pop:
            mark(4);
            if (insn.operand_count >= 1) {
                mark_operand(insn.operands[0]);
            }
            return;
        case codegen::Op::Leave:
            mark(4);
            mark(5);
            return;
        case codegen::Op::Cmp:
        case codegen::Op::Test:
        case codegen::Op::Nop:
        case codegen::Op::Fld:
        case codegen::Op::Jmp:
        case codegen::Op::Jcc:
        case codegen::Op::Ret:
            return;
        default:
            break;
    }
    if (insn.operand_count >= 1) {
        mark_operand(insn.operands[0]);
    }
}

bool writes_gpr32(const codegen::DecodedInsn& insn, u8 gpr) {
    std::array<bool, 8> written{};
    mark_written_gpr32(insn, &written);
    return written[gpr];
}

bool lea_node_disp(const codegen::DecodedInsn& insn, u8* dst_gpr,
                   std::int64_t* disp) {
    if (insn.op != codegen::Op::Lea || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    const codegen::Operand& src = insn.operands[1];
    if (dst.kind != codegen::OperandKind::Reg ||
        dst.reg.cls != codegen::RegClass::Gpr32 || dst.width_bits != 32) {
        return false;
    }
    u8 gpr = 0;
    if (!reg_to_gpr32(dst.reg, &gpr)) {
        return false;
    }
    if (src.kind != codegen::OperandKind::Mem) {
        return false;
    }
    const codegen::MemOperand& mem = src.mem;
    if (!mem.has_base || mem.base.cls != codegen::RegClass::Gpr32 ||
        mem.base.index != static_cast<u8>(codegen::Gpr32::Ebp)) {
        return false;
    }
    if (mem.has_index || !mem.has_disp || mem.address_width_bits != 32) {
        return false;
    }
    if (mem.segment != codegen::SegOverride::Ss &&
        mem.segment != codegen::SegOverride::None) {
        return false;
    }
    *dst_gpr = gpr;
    *disp = mem.disp;
    return true;
}

bool is_fs0_mem_operand(const codegen::Operand& op) {
    if (op.kind != codegen::OperandKind::Mem) {
        return false;
    }
    const codegen::MemOperand& mem = op.mem;
    if (mem.segment != codegen::SegOverride::Fs) {
        return false;
    }
    if (mem.has_base || mem.has_index) {
        return false;
    }
    if (mem.has_disp && mem.disp != 0) {
        return false;
    }
    return mem.address_width_bits == 32;
}

enum class Fs0Use { None, Read, Write, Other };

Fs0Use fs0_use(const codegen::DecodedInsn& insn) {
    for (u8 i = 0; i < insn.operand_count; ++i) {
        if (!is_fs0_mem_operand(insn.operands[i])) {
            continue;
        }
        switch (insn.op) {
            case codegen::Op::Mov:
                if (i == 0) {
                    return Fs0Use::Write;
                }
                if (i == 1) {
                    return Fs0Use::Read;
                }
                return Fs0Use::Other;
            case codegen::Op::Push:
                return Fs0Use::Read;
            case codegen::Op::Pop:
                return Fs0Use::Write;
            case codegen::Op::Lea:
                continue;  // address computation, not a memory access
            default:
                return Fs0Use::Other;
        }
    }
    return Fs0Use::None;
}

bool is_fs0_store(const codegen::DecodedInsn& insn, u8* src_gpr) {
    if (insn.op != codegen::Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    const codegen::Operand& src = insn.operands[1];
    if (!is_fs0_mem_operand(dst)) {
        return false;
    }
    if (src.kind != codegen::OperandKind::Reg ||
        src.reg.cls != codegen::RegClass::Gpr32 || src.reg.index >= 8 ||
        src.width_bits != 32) {
        return false;
    }
    *src_gpr = src.reg.index;
    return true;
}

bool is_mov_reg_fs0_read(const codegen::DecodedInsn& insn, u8* dst_gpr) {
    if (insn.op != codegen::Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    if (dst.kind != codegen::OperandKind::Reg ||
        dst.reg.cls != codegen::RegClass::Gpr32 || dst.reg.index >= 8 ||
        dst.width_bits != 32) {
        return false;
    }
    if (!is_fs0_mem_operand(insn.operands[1])) {
        return false;
    }
    *dst_gpr = dst.reg.index;
    return true;
}

bool is_push_imm32(const codegen::DecodedInsn& insn, u32* value) {
    if (insn.op != codegen::Op::Push || insn.operand_count < 1) {
        return false;
    }
    const codegen::Operand& op = insn.operands[0];
    if (op.kind != codegen::OperandKind::Imm || op.imm_relative ||
        op.width_bits != 32) {
        return false;
    }
    if (op.imm_width_bits != 8 && op.imm_width_bits != 32) {
        return false;
    }
    if (value != nullptr) {
        *value = static_cast<u32>(op.imm);
    }
    return true;
}

bool is_push_imm32_physical(const codegen::DecodedInsn& insn, u32* value) {
    if (!is_push_imm32(insn, value)) {
        return false;
    }
    return insn.operands[0].imm_width_bits == 32;
}

bool is_push_minus_one(const codegen::DecodedInsn& insn) {
    u32 value = 0;
    return is_push_imm32(insn, &value) && value == 0xFFFFFFFFu;
}

bool is_push_reg32_any(const codegen::DecodedInsn& insn) {
    if (insn.op != codegen::Op::Push || insn.operand_count < 1) {
        return false;
    }
    const codegen::Operand& op = insn.operands[0];
    return op.kind == codegen::OperandKind::Reg &&
           op.reg.cls == codegen::RegClass::Gpr32 && op.width_bits == 32;
}

bool is_push_reg32(const codegen::DecodedInsn& insn, u8 gpr) {
    if (insn.op != codegen::Op::Push || insn.operand_count < 1) {
        return false;
    }
    const codegen::Operand& op = insn.operands[0];
    return op.kind == codegen::OperandKind::Reg &&
           op.reg.cls == codegen::RegClass::Gpr32 && op.reg.index == gpr &&
           op.width_bits == 32;
}

bool is_pop_reg32(const codegen::DecodedInsn& insn) {
    if (insn.op != codegen::Op::Pop || insn.operand_count < 1) {
        return false;
    }
    const codegen::Operand& op = insn.operands[0];
    return op.kind == codegen::OperandKind::Reg &&
           op.reg.cls == codegen::RegClass::Gpr32 && op.width_bits == 32;
}

bool is_mov_mem_ebp_esp(const codegen::DecodedInsn& insn,
                        std::int64_t* disp) {
    if (insn.op != codegen::Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    const codegen::Operand& src = insn.operands[1];
    if (dst.kind != codegen::OperandKind::Mem || src.kind != codegen::OperandKind::Reg) {
        return false;
    }
    if (dst.width_bits != 32 || dst.mem.address_width_bits != 32 ||
        !dst.mem.has_base ||
        dst.mem.base.cls != codegen::RegClass::Gpr32 ||
        dst.mem.base.index != static_cast<u8>(codegen::Gpr32::Ebp) ||
        dst.mem.has_index || !dst.mem.has_disp) {
        return false;
    }
    if (dst.mem.segment != codegen::SegOverride::Ss &&
        dst.mem.segment != codegen::SegOverride::None) {
        return false;
    }
    if (src.reg.cls != codegen::RegClass::Gpr32 ||
        src.reg.index != static_cast<u8>(codegen::Gpr32::Esp) ||
        src.width_bits != 32) {
        return false;
    }
    *disp = dst.mem.disp;
    return true;
}

bool is_mov_reg_ebp_disp(const codegen::DecodedInsn& insn, u8* dst_gpr,
                         std::int64_t* disp) {
    if (insn.op != codegen::Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    const codegen::Operand& src = insn.operands[1];
    if (dst.kind != codegen::OperandKind::Reg ||
        dst.reg.cls != codegen::RegClass::Gpr32 || dst.reg.index >= 8 ||
        dst.width_bits != 32) {
        return false;
    }
    if (src.kind != codegen::OperandKind::Mem) {
        return false;
    }
    const codegen::MemOperand& mem = src.mem;
    if (src.width_bits != 32 || mem.address_width_bits != 32 ||
        !mem.has_base || mem.base.cls != codegen::RegClass::Gpr32 ||
        mem.base.index != static_cast<u8>(codegen::Gpr32::Ebp) ||
        mem.has_index || !mem.has_disp) {
        return false;
    }
    if (mem.segment != codegen::SegOverride::Ss &&
        mem.segment != codegen::SegOverride::None) {
        return false;
    }
    *dst_gpr = dst.reg.index;
    *disp = mem.disp;
    return true;
}

bool direct_call_target(const codegen::DecodedInsn& insn, guest_ea* target) {
    if (insn.op != codegen::Op::Call ||
        insn.branch != codegen::BranchKind::Direct ||
        !insn.branch_target.has_value()) {
        return false;
    }
    *target = *insn.branch_target;
    return true;
}

// ---------------------------------------------------------------------------
// Explicit normal windows (caller supplied; never recovered from 03 extent).
// ---------------------------------------------------------------------------

bool validate_window(const loader::PeImage& image,
                     const EhPlanCodeWindow& window, std::string* error) {
    if (window.begin >= window.end) {
        if (error != nullptr) {
            *error = "window begin >= end at " + hex_ea(window.begin);
        }
        return false;
    }
    const CodeRegion region = executable_region(image, window.begin);
    if (!region.valid) {
        if (error != nullptr) {
            *error = "window begin " + hex_ea(window.begin) +
                     " is not in an executable raw-backed PE section";
        }
        return false;
    }
    const std::uint64_t length =
        static_cast<std::uint64_t>(window.end) - window.begin;
    if (length > region.available) {
        if (error != nullptr) {
            *error = "window " + hex_ea(window.begin) + ".." +
                     hex_ea(window.end) +
                     " is not fully inside one executable raw-backed section";
        }
        return false;
    }
    return true;
}

bool normalize_windows(const loader::PeImage& image,
                       std::span<const EhPlanCodeWindow> input,
                       std::vector<EhPlanCodeWindow>* original,
                       std::vector<EhPlanCodeWindow>* merged,
                       std::string* error) {
    original->assign(input.begin(), input.end());
    for (const EhPlanCodeWindow& window : *original) {
        if (!validate_window(image, window, error)) {
            return false;
        }
    }
    std::sort(original->begin(), original->end(),
              [](const EhPlanCodeWindow& left, const EhPlanCodeWindow& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.end < right.end;
              });
    original->erase(
        std::unique(original->begin(), original->end(),
                    [](const EhPlanCodeWindow& left,
                       const EhPlanCodeWindow& right) {
                        return left.begin == right.begin &&
                               left.end == right.end;
                    }),
        original->end());

    for (const EhPlanCodeWindow& window : *original) {
        if (merged->empty()) {
            merged->push_back(window);
            continue;
        }
        EhPlanCodeWindow& back = merged->back();
        bool can_merge = window.begin < back.end;
        if (window.begin == back.end) {
            const loader::PeSection* left_section =
                section_for_ea(image, back.begin);
            const loader::PeSection* right_section =
                section_for_ea(image, window.begin);
            can_merge = left_section != nullptr && left_section == right_section;
        }
        if (can_merge) {
            if (window.end > back.end) {
                back.end = window.end;
            }
        } else {
            merged->push_back(window);
        }
    }
    for (const EhPlanCodeWindow& window : *merged) {
        if (!validate_window(image, window, error)) {
            return false;
        }
    }
    return true;
}

struct WindowInsn {
    guest_ea ea = 0;
    u8 length = 0;
    codegen::DecodedInsn insn;
    std::size_t window_index = 0;
};

struct WindowScan {
    bool present = false;
    std::vector<EhPlanCodeWindow> original;
    std::vector<EhPlanCodeWindow> merged;
    std::set<guest_ea> boundaries;
    std::vector<WindowInsn> insns;
    std::map<guest_ea, std::size_t> by_ea;
};

bool scan_windows(const loader::PeImage& image,
                  std::span<const EhPlanCodeWindow> input, WindowScan* out,
                  std::string* error) {
    *out = WindowScan{};
    if (input.empty()) {
        return true;
    }
    std::vector<EhPlanCodeWindow> merged;
    if (!normalize_windows(image, input, &out->original, &merged, error)) {
        return false;
    }
    out->merged = std::move(merged);
    if (out->merged.empty()) {
        return true;
    }
    std::size_t window_index = 0;
    for (const EhPlanCodeWindow& window : out->merged) {
        guest_ea cursor = window.begin;
        while (cursor < window.end) {
            out->boundaries.insert(cursor);
            WindowInsn item;
            item.ea = cursor;
            item.window_index = window_index;
            std::string detail;
            const DecodeStatus status =
                decode_at(image, cursor, window.end, &item.insn, &detail);
            if (status != DecodeStatus::Ok) {
                if (error != nullptr) {
                    *error = "window " + hex_ea(window.begin) + ".." +
                             hex_ea(window.end) + " decode failed at " +
                             hex_ea(cursor) + ": " + detail;
                }
                return false;
            }
            item.length = item.insn.length;
            if (static_cast<std::uint64_t>(cursor) + item.length >
                window.end) {
                if (error != nullptr) {
                    *error = "window " + hex_ea(window.begin) + ".." +
                             hex_ea(window.end) +
                             " instruction crosses end at " + hex_ea(cursor);
                }
                return false;
            }
            out->by_ea.emplace(cursor, out->insns.size());
            out->insns.push_back(std::move(item));
            cursor += out->insns.back().length;
        }
        if (cursor != window.end) {
            if (error != nullptr) {
                *error = "window " + hex_ea(window.begin) + ".." +
                         hex_ea(window.end) + " did not end on a boundary";
            }
            return false;
        }
        ++window_index;
    }
    for (const EhPlanCodeWindow& window : out->original) {
        if (out->boundaries.find(window.begin) == out->boundaries.end()) {
            if (error != nullptr) {
                *error = "window begin " + hex_ea(window.begin) +
                         " is not an instruction boundary of the merged decode";
            }
            return false;
        }
    }
    out->present = true;
    return true;
}

bool in_windows(const WindowScan& scan, guest_ea ea) {
    for (const EhPlanCodeWindow& window : scan.merged) {
        if (ea >= window.begin && ea < window.end) {
            return true;
        }
    }
    return false;
}

bool check_known_eas(
    const WindowScan& scan,
    const std::vector<std::pair<guest_ea, std::string>>& known,
    std::string* error) {
    if (!scan.present) {
        return true;
    }
    for (const auto& item : known) {
        if (item.first == 0) {
            continue;
        }
        if (in_windows(scan, item.first)) {
            if (error != nullptr) {
                *error = "normal window contains known " + item.second +
                         " EA " + hex_ea(item.first);
            }
            return false;
        }
    }
    return true;
}

// A derived Drop/Expand site must be inside a normal window and on a merged
// decode instruction boundary when the caller supplied windows.
bool check_sites_in_windows(const WindowScan& scan,
                            const std::vector<EhEmitSite>& sites,
                            std::string* error) {
    if (!scan.present) {
        return true;
    }
    for (const EhEmitSite& site : sites) {
        if (!in_windows(scan, site.ea)) {
            if (error != nullptr) {
                *error = "site " + hex_ea(site.ea) +
                         " is not inside any normal window";
            }
            return false;
        }
        if (scan.boundaries.find(site.ea) == scan.boundaries.end()) {
            if (error != nullptr) {
                *error = "site " + hex_ea(site.ea) +
                         " is not an instruction boundary of the normal "
                         "windows";
            }
            return false;
        }
    }
    return true;
}

bool check_state_writes_not_covered(const EhFunctionPlan& plan,
                                    const std::vector<EhEmitSite>& sites,
                                    std::string* error) {
    for (const StateWrite& write : plan.state_writes) {
        for (const EhEmitSite& site : sites) {
            if (write.ea == site.ea) {
                if (error != nullptr) {
                    *error = "state write EA " + hex_ea(write.ea) +
                             " is covered by Drop/Expand site " +
                             hex_ea(site.ea);
                }
                return false;
            }
        }
    }
    return true;
}

void sort_sites(std::vector<EhEmitSite>* sites) {
    std::sort(sites->begin(), sites->end(),
              [](const EhEmitSite& left, const EhEmitSite& right) {
                  if (left.ea != right.ea) {
                      return left.ea < right.ea;
                  }
                  return static_cast<int>(left.kind) <
                         static_cast<int>(right.kind);
              });
}

void sort_slots(std::vector<EhEmitSlot>* slots) {
    std::sort(slots->begin(), slots->end(),
              [](const EhEmitSlot& left, const EhEmitSlot& right) {
                  if (left.kind != right.kind) {
                      return static_cast<int>(left.kind) <
                             static_cast<int>(right.kind);
                  }
                  return left.ebp_disp < right.ebp_disp;
              });
}

// ---------------------------------------------------------------------------
// C++ EH standard prologue/epilogue.
// ---------------------------------------------------------------------------

bool build_cxx_plan(const loader::PeImage& image,
                    const EhFunctionPlan& plan,
                    const EhEmitOwnerInput* input,
                    const WindowScan* scan,
                    const EhRecognitionManifest* recognition,
                    EhEmitPlan* out, std::string* error) {
    DiagnosticsFinisher finish_guard{&out->diagnostics};
    const guest_ea anchor = plan.owner_candidate_anchor_ea;
    out->owner_candidate_anchor_ea = anchor;
    out->funcinfo_ea = plan.funcinfo_ea;
    out->registration_kind = plan.registration_kind;
    out->role = plan.role;
    if (input != nullptr && input->function_entry_ea != 0) {
        out->entry_bound = true;
        out->function_entry_ea = input->function_entry_ea;
    } else {
        out->diagnostics.push_back(
            "eh_emit_entry_unbound: owner_candidate_anchor_ea=" +
            hex_ea(anchor));
    }
    out->state_slot_known = plan.state_slot_known;
    out->state_slot_ebp_disp = plan.state_slot_ebp_disp;
    out->registered_handler_ea = plan.registered_handler_ea;
    out->handler_stub_ea = plan.handler_stub_ea;
    out->handler_stub_not_generated = true;
    out->handler_stub_terminate_if_entry = true;
    for (const FuncletPlan& funclet : plan.funclets) {
        EhEmitFunclet emit;
        emit.ea = funclet.ea;
        emit.kind = funclet.kind;
        emit.exit_kind = funclet.exit_kind;
        emit.ret_ea = funclet.ret_ea;
        emit.continuation_ea = funclet.continuation_ea;
        emit.omit_in_owner = true;
        emit.terminate_if_entry = true;
        out->funclets.push_back(emit);
    }

    const WindowScan* windows = scan;
    const bool have_windows = windows != nullptr && windows->present;

    if (have_windows) {
        std::vector<std::pair<guest_ea, std::string>> known;
        for (const FuncletPlan& funclet : plan.funclets) {
            const std::string label =
                std::string("funclet(") +
                (funclet.kind == FuncletKind::Handler ? "handler)"
                                                   : "unwind_action)");
            known.emplace_back(funclet.ea, label);
            if (funclet.ret_ea != 0) {
                known.emplace_back(funclet.ret_ea, "handler exit ret");
            }
            if (funclet.continuation_ea != 0) {
                known.emplace_back(funclet.continuation_ea,
                                   "handler continuation");
            }
        }
        if (plan.registered_handler_ea != 0) {
            known.emplace_back(plan.registered_handler_ea,
                               "registered handler");
        }
        if (plan.handler_stub_ea != 0) {
            known.emplace_back(plan.handler_stub_ea, "handler stub");
        }
        for (const EhTryPlan& try_plan : plan.tries) {
            for (const EhHandlerPlan& handler : try_plan.handlers) {
                if (handler.address_of_handler_ea != 0) {
                    known.emplace_back(handler.address_of_handler_ea,
                                       "handler address");
                }
            }
        }
        if (!check_known_eas(*windows, known, error)) {
            return false;
        }
    }

    bool derived = false;
    if (plan.registration_kind != EhPatternKind::CppEhStandardPrologue) {
        out->diagnostics.push_back(
            "eh_emit_unsupported_prologue_kind: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " kind=" +
            std::string(eh_pattern_kind_name(plan.registration_kind)));
    } else if (!plan.state_slot_analyzed || !plan.state_slot_known) {
        out->diagnostics.push_back(
            "eh_emit_state_slot_unavailable: owner_candidate_anchor_ea=" +
            hex_ea(anchor));
    } else if (recognition == nullptr) {
        out->diagnostics.push_back(
            "eh_emit_recognition_missing: owner_candidate_anchor_ea=" +
            hex_ea(anchor));
    } else {
        std::vector<const EhCandidate*> accepted;
        bool saw_any = false;
        bool saw_standard = false;
        for (const EhCandidate& candidate : recognition->candidates) {
            if (candidate.ea != anchor) {
                continue;
            }
            saw_any = true;
            if (candidate.kind != EhPatternKind::CppEhStandardPrologue) {
                continue;
            }
            saw_standard = true;
            if (candidate.status == EhCandidateStatus::PatternCandidate) {
                accepted.push_back(&candidate);
            }
        }
        if (accepted.empty()) {
            if (!saw_any) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_candidate_missing: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor));
            } else if (!saw_standard) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_kind_mismatch: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor));
            } else {
                out->diagnostics.push_back(
                    "eh_emit_recognition_not_accepted: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor));
            }
            return true;
        }

        const std::array<const char*, 4> required_roles = {
            "push_minus_one", "push_handler", "fs0_read", "fs0_write"};
        std::map<std::string, std::set<guest_ea>> role_eas;
        for (const EhCandidate* candidate : accepted) {
            for (const EhInstructionEvidence& ev : candidate->evidence) {
                for (const char* role : required_roles) {
                    if (ev.role == role) {
                        role_eas[role].insert(ev.ea);
                    }
                }
            }
        }
        bool evidence_ok = true;
        for (const char* role : required_roles) {
            const auto& eas = role_eas[role];
            if (eas.empty()) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_evidence_missing: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) + " role=" + role);
                evidence_ok = false;
            } else if (eas.size() > 1) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_evidence_ambiguous: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) + " role=" + role);
                evidence_ok = false;
            }
        }
        if (!evidence_ok) {
            return true;
        }
        const guest_ea push_minus_one_ea = *role_eas["push_minus_one"].begin();
        const guest_ea push_handler_ea = *role_eas["push_handler"].begin();
        const guest_ea fs0_read_ea = *role_eas["fs0_read"].begin();
        const guest_ea fs0_write_ea = *role_eas["fs0_write"].begin();

        if (fs0_write_ea != plan.state_slot_fs_write_ea) {
            out->diagnostics.push_back(
                "eh_emit_state_slot_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) +
                " evidence_fs0_write_ea=" + hex_ea(fs0_write_ea) +
                " state_slot_fs_write_ea=" +
                hex_ea(plan.state_slot_fs_write_ea));
            return true;
        }
        if (plan.state_slot_lea_ea == 0) {
            out->diagnostics.push_back(
                "eh_emit_state_slot_lea_missing: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor));
            return true;
        }
        const guest_ea fs_write_ea = plan.state_slot_fs_write_ea;
        if (fs_write_ea <= anchor) {
            out->diagnostics.push_back(
                "eh_emit_state_slot_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " fs_write_ea=" + hex_ea(fs_write_ea));
            return true;
        }

        struct PrologueInsn {
            guest_ea ea = 0;
            u8 length = 0;
            codegen::DecodedInsn insn;
        };
        std::vector<PrologueInsn> seq;
        std::map<guest_ea, std::size_t> seq_index;
        guest_ea cursor = anchor;
        std::size_t count = 0;
        bool decode_ok = true;
        while (cursor < fs_write_ea) {
            if (count >= kPrologueScanLimit) {
                out->diagnostics.push_back(
                    "eh_emit_prologue_scan_limit: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) + " ea=" + hex_ea(cursor));
                decode_ok = false;
                break;
            }
            codegen::DecodedInsn insn;
            std::string detail;
            const DecodeStatus status = decode_at(image, cursor, 0, &insn, &detail);
            if (status != DecodeStatus::Ok) {
                out->diagnostics.push_back(
                    "eh_emit_prologue_decode_failed: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) + " ea=" + hex_ea(cursor) + " " + detail);
                decode_ok = false;
                break;
            }
            if (insn.flow == codegen::FlowClass::Jump ||
                insn.flow == codegen::FlowClass::Conditional ||
                insn.flow == codegen::FlowClass::Return ||
                insn.flow == codegen::FlowClass::Unsupported) {
                out->diagnostics.push_back(
                    "eh_emit_prologue_control_flow: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) + " ea=" + hex_ea(cursor));
                decode_ok = false;
                break;
            }
            if (static_cast<std::uint64_t>(cursor) + insn.length >
                fs_write_ea) {
                out->diagnostics.push_back(
                    "eh_emit_state_slot_mismatch: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) +
                    " instruction crosses fs0_write_ea at " +
                    hex_ea(cursor));
                decode_ok = false;
                break;
            }
            PrologueInsn item;
            item.ea = cursor;
            item.length = insn.length;
            item.insn = insn;
            seq_index.emplace(cursor, seq.size());
            seq.push_back(std::move(item));
            cursor += insn.length;
            ++count;
        }
        if (!decode_ok) {
            return true;
        }
        if (cursor != fs_write_ea) {
            out->diagnostics.push_back(
                "eh_emit_state_slot_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) +
                " fs0_write_ea is not a linear decode boundary");
            return true;
        }

        auto seq_at = [&seq_index, &seq](guest_ea ea)
            -> const PrologueInsn* {
            const auto it = seq_index.find(ea);
            if (it == seq_index.end()) {
                return nullptr;
            }
            return &seq[it->second];
        };
        auto missing_evidence_boundary = [&out, anchor](const char* what,
                                                        guest_ea ea) {
            out->diagnostics.push_back(
                "eh_emit_prologue_evidence_not_boundary: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " what=" + what + " ea=" + hex_ea(ea));
        };

        const PrologueInsn* push_minus_one = seq_at(push_minus_one_ea);
        const PrologueInsn* push_handler = seq_at(push_handler_ea);
        const PrologueInsn* fs0_read = seq_at(fs0_read_ea);
        const PrologueInsn* node_lea = seq_at(plan.state_slot_lea_ea);
        if (push_minus_one == nullptr) {
            missing_evidence_boundary("push_minus_one", push_minus_one_ea);
        }
        if (push_handler == nullptr) {
            missing_evidence_boundary("push_handler", push_handler_ea);
        }
        if (fs0_read == nullptr) {
            missing_evidence_boundary("fs0_read", fs0_read_ea);
        }
        if (node_lea == nullptr) {
            missing_evidence_boundary("state_slot_lea", plan.state_slot_lea_ea);
        }
        if (push_minus_one == nullptr || push_handler == nullptr ||
            fs0_read == nullptr || node_lea == nullptr) {
            return true;
        }
        if (!is_push_minus_one(push_minus_one->insn)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_shape_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " what=push_minus_one ea=" +
                hex_ea(push_minus_one_ea));
            return true;
        }
        u32 handler_imm = 0;
        if (!is_push_imm32_physical(push_handler->insn, &handler_imm)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_shape_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " what=push_handler ea=" +
                hex_ea(push_handler_ea));
            return true;
        }
        if (handler_imm != plan.registered_handler_ea) {
            out->diagnostics.push_back(
                "eh_emit_prologue_handler_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " pushed=" + hex_ea(handler_imm) +
                " registered_handler_ea=" +
                hex_ea(plan.registered_handler_ea));
            return true;
        }
        u8 fs_read_dst = 0;
        if (!is_mov_reg_fs0_read(fs0_read->insn, &fs_read_dst)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_fs0_read_shape: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(fs0_read_ea));
            return true;
        }
        u8 lea_dst = 0;
        std::int64_t lea_disp = 0;
        if (!lea_node_disp(node_lea->insn, &lea_dst, &lea_disp) ||
            lea_disp !=
                static_cast<std::int64_t>(plan.state_slot_ebp_disp) - 8) {
            out->diagnostics.push_back(
                "eh_emit_state_slot_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " node_lea_ea=" +
                hex_ea(plan.state_slot_lea_ea));
            return true;
        }
        codegen::DecodedInsn fs_write_insn;
        {
            std::string detail;
            if (decode_at(image, fs_write_ea, 0, &fs_write_insn, &detail) !=
                DecodeStatus::Ok) {
                out->diagnostics.push_back(
                    "eh_emit_prologue_decode_failed: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor) + " ea=" + hex_ea(fs_write_ea) + " " +
                    detail);
                return true;
            }
        }
        u8 fs_write_src = 0;
        if (!is_fs0_store(fs_write_insn, &fs_write_src)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_shape_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " what=fs0_write ea=" +
                hex_ea(fs_write_ea));
            return true;
        }
        if (fs_write_src != lea_dst) {
            out->diagnostics.push_back(
                "eh_emit_state_slot_mismatch: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " fs0_write_ea=" + hex_ea(fs_write_ea));
            return true;
        }

        const auto lea_index_it = seq_index.find(plan.state_slot_lea_ea);
        const std::size_t lea_index = lea_index_it->second;
        bool have_prev_before_lea = lea_index > 0;
        const std::size_t lea_prev_index =
            have_prev_before_lea ? lea_index - 1 : 0;

        // Find the unique push of R while R still holds the fs:[0] value read
        // above. The instruction immediately before the node lea is reserved
        // for the PrologueSavedRegPush rule, so it is not a saved-fs candidate.
        const std::size_t read_index = seq_index.find(fs0_read_ea)->second;
        bool live = true;
        std::vector<guest_ea> saved_fs_pushes;
        for (std::size_t i = read_index + 1; i < seq.size(); ++i) {
            const PrologueInsn& item = seq[i];
            if (is_push_reg32(item.insn, fs_read_dst) && live) {
                if (!(have_prev_before_lea && i == lea_prev_index)) {
                    saved_fs_pushes.push_back(item.ea);
                }
            }
            if (writes_gpr32(item.insn, fs_read_dst)) {
                live = false;
            }
        }
        if (saved_fs_pushes.empty()) {
            out->diagnostics.push_back(
                "eh_emit_saved_fs_push_missing: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor));
            return true;
        }
        if (saved_fs_pushes.size() > 1) {
            out->diagnostics.push_back(
                "eh_emit_saved_fs_push_ambiguous: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor));
            return true;
        }
        const guest_ea saved_fs_push_ea = saved_fs_pushes.front();

        bool have_saved_reg_push = false;
        guest_ea saved_reg_push_ea = 0;
        if (have_prev_before_lea &&
            is_push_reg32_any(seq[lea_prev_index].insn)) {
            have_saved_reg_push = true;
            saved_reg_push_ea = seq[lea_prev_index].ea;
        }

        // Prologue ESP capture immediately after the fs:[0] write.
        bool have_esp_capture = false;
        guest_ea esp_capture_ea = 0;
        std::int32_t esp_capture_disp = 0;
        {
            const guest_ea next_ea = fs_write_ea + fs_write_insn.length;
            codegen::DecodedInsn next_insn;
            std::string detail;
            if (decode_at(image, next_ea, 0, &next_insn, &detail) ==
                DecodeStatus::Ok) {
                std::int64_t cap_disp = 0;
                if (is_mov_mem_ebp_esp(next_insn, &cap_disp) &&
                    cap_disp >=
                        static_cast<std::int64_t>(
                            std::numeric_limits<std::int32_t>::min()) &&
                    cap_disp <=
                        static_cast<std::int64_t>(
                            std::numeric_limits<std::int32_t>::max())) {
                    have_esp_capture = true;
                    esp_capture_ea = next_ea;
                    esp_capture_disp = static_cast<std::int32_t>(cap_disp);
                }
            }
        }

        auto add_site = [&out](guest_ea ea, EhEmitSiteKind kind,
                               EhEmitAction action) {
            EhEmitSite site;
            site.ea = ea;
            site.kind = kind;
            site.action = action;
            out->sites.push_back(site);
        };
        add_site(push_minus_one_ea, EhEmitSiteKind::ProloguePushMinusOne,
                 EhEmitAction::DropStructure);
        add_site(push_handler_ea, EhEmitSiteKind::ProloguePushHandler,
                 EhEmitAction::DropStructure);
        add_site(fs0_read_ea, EhEmitSiteKind::PrologueFs0Read,
                 EhEmitAction::DropStructure);
        add_site(saved_fs_push_ea,
                 EhEmitSiteKind::ProloguePushSavedFsChain,
                 EhEmitAction::DropStructure);
        if (have_saved_reg_push) {
            add_site(saved_reg_push_ea, EhEmitSiteKind::PrologueSavedRegPush,
                     EhEmitAction::DropStructure);
        }
        add_site(plan.state_slot_lea_ea, EhEmitSiteKind::PrologueNodeLea,
                 EhEmitAction::DropStructure);
        add_site(fs_write_ea, EhEmitSiteKind::PrologueFs0Write,
                 EhEmitAction::DropStructure);
        if (have_esp_capture) {
            add_site(esp_capture_ea, EhEmitSiteKind::PrologueEspCapture,
                     EhEmitAction::DropStructure);
        }

        // Slots: state keep, registration node drop, optional saved ESP drop.
        {
            EhEmitSlot state_slot;
            state_slot.ebp_disp = plan.state_slot_ebp_disp;
            state_slot.kind = EhEmitSlot::Kind::StateSlot;
            state_slot.action = EhEmitAction::KeepNormal;
            out->slots.push_back(state_slot);

            EhEmitSlot node_slot;
            node_slot.ebp_disp = plan.state_slot_ebp_disp - 8;
            node_slot.kind = EhEmitSlot::Kind::RegistrationNode;
            node_slot.action = EhEmitAction::DropStructure;
            out->slots.push_back(node_slot);

            if (have_esp_capture) {
                EhEmitSlot esp_slot;
                esp_slot.ebp_disp = esp_capture_disp;
                esp_slot.kind = EhEmitSlot::Kind::SavedEsp;
                esp_slot.action = EhEmitAction::DropStructure;
                out->slots.push_back(esp_slot);
            }
        }

        // Epilogue: exactly one fs:[0] write other than the prologue write.
        if (!have_windows) {
            out->diagnostics.push_back(
                "eh_emit_windows_missing: owner_candidate_anchor_ea=" +
                hex_ea(anchor));
        } else {
            std::vector<std::size_t> epilogue_writes;
            std::vector<guest_ea> fs_accesses;
            for (std::size_t i = 0; i < windows->insns.size(); ++i) {
                const WindowInsn& item = windows->insns[i];
                const Fs0Use use = fs0_use(item.insn);
                if (use == Fs0Use::None) {
                    continue;
                }
                fs_accesses.push_back(item.ea);
                if (use == Fs0Use::Write && item.ea != fs_write_ea) {
                    epilogue_writes.push_back(i);
                }
            }

            guest_ea restore_ea = 0;
            bool restore_shape_ok = false;
            u8 restore_src = 0;
            if (epilogue_writes.size() == 0) {
                out->diagnostics.push_back(
                    "eh_emit_epilogue_unresolved: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor));
            } else if (epilogue_writes.size() > 1) {
                out->diagnostics.push_back(
                    "eh_emit_epilogue_ambiguous: "
                    "owner_candidate_anchor_ea=" +
                    hex_ea(anchor));
            } else {
                const std::size_t idx = epilogue_writes.front();
                restore_ea = windows->insns[idx].ea;
                if (is_fs0_store(windows->insns[idx].insn, &restore_src)) {
                    restore_shape_ok = true;
                } else {
                    out->diagnostics.push_back(
                        "eh_emit_epilogue_fs0_write_shape: "
                        "owner_candidate_anchor_ea=" +
                        hex_ea(anchor) + " ea=" + hex_ea(restore_ea));
                }
                if (restore_shape_ok) {
                    bool node_read_ok = false;
                    guest_ea node_read_ea = 0;
                    if (idx > 0 &&
                        windows->insns[idx - 1].window_index ==
                            windows->insns[idx].window_index) {
                        u8 read_dst = 0;
                        std::int64_t read_disp = 0;
                        const WindowInsn& prev = windows->insns[idx - 1];
                        if (is_mov_reg_ebp_disp(prev.insn, &read_dst,
                                                &read_disp) &&
                            read_disp ==
                                static_cast<std::int64_t>(
                                    plan.state_slot_ebp_disp) -
                                    8 &&
                            read_dst == restore_src) {
                            node_read_ok = true;
                            node_read_ea = prev.ea;
                        }
                    }
                    if (!node_read_ok) {
                        out->diagnostics.push_back(
                            "eh_emit_epilogue_node_read_unresolved: "
                            "owner_candidate_anchor_ea=" +
                            hex_ea(anchor) + " restore_ea=" +
                            hex_ea(restore_ea));
                    } else {
                        add_site(node_read_ea,
                                 EhEmitSiteKind::EpilogueNodeRead,
                                 EhEmitAction::DropStructure);
                        add_site(restore_ea,
                                 EhEmitSiteKind::EpilogueFs0Restore,
                                 EhEmitAction::DropStructure);
                        out->has_epilogue = true;
                        out->epilogue_ea = restore_ea;
                        out->epilogue_helper_ea = 0;

                        bool next_in_window = false;
                        const WindowInsn* next = nullptr;
                        if (idx + 1 < windows->insns.size() &&
                            windows->insns[idx + 1].window_index ==
                                windows->insns[idx].window_index) {
                            next_in_window = true;
                            next = &windows->insns[idx + 1];
                        }
                        const bool next_is_pop =
                            next_in_window && is_pop_reg32(next->insn);
                        if (have_saved_reg_push) {
                            if (next_is_pop) {
                                add_site(next->ea,
                                         EhEmitSiteKind::EpilogueSavedRegPop,
                                         EhEmitAction::DropStructure);
                            } else {
                                out->diagnostics.push_back(
                                    "eh_emit_epilogue_saved_pop_missing: "
                                    "owner_candidate_anchor_ea=" +
                                    hex_ea(anchor) + " restore_ea=" +
                                    hex_ea(restore_ea));
                            }
                        } else if (next_is_pop) {
                            out->diagnostics.push_back(
                                "eh_emit_unexpected_epilogue_pop: "
                                "owner_candidate_anchor_ea=" +
                                hex_ea(anchor) + " pop_ea=" +
                                hex_ea(next->ea));
                        }
                    }
                }
            }

            // Every fs:[0] access inside a normal window must be classified.
            std::set<guest_ea> classified_fs;
            classified_fs.insert(fs0_read_ea);
            classified_fs.insert(fs_write_ea);
            if (restore_ea != 0) {
                classified_fs.insert(restore_ea);
            }
            for (guest_ea ea : fs_accesses) {
                if (classified_fs.find(ea) == classified_fs.end()) {
                    out->diagnostics.push_back(
                        "eh_emit_unclassified_fs0_access: "
                        "owner_candidate_anchor_ea=" +
                        hex_ea(anchor) + " ea=" + hex_ea(ea));
                }
            }
            for (const EhFs0Access& access : recognition->fs0_accesses) {
                const guest_ea ea = access.insn.ea;
                if (!in_windows(*windows, ea)) {
                    continue;
                }
                if (classified_fs.find(ea) == classified_fs.end()) {
                    out->diagnostics.push_back(
                        "eh_emit_unclassified_fs0_access: "
                        "owner_candidate_anchor_ea=" +
                        hex_ea(anchor) + " ea=" + hex_ea(ea));
                }
            }
        }

        sort_sites(&out->sites);
        sort_slots(&out->slots);
        derived = true;

        if (out->entry_bound) {
            for (const EhEmitSite& site : out->sites) {
                if (site.ea == out->function_entry_ea) {
                    if (error != nullptr) {
                        *error = "Drop/Expand site " + hex_ea(site.ea) +
                                 " equals the bound function entry";
                    }
                    return false;
                }
            }
        }
        if (have_windows &&
            !check_sites_in_windows(*windows, out->sites, error)) {
            return false;
        }
        if (!check_state_writes_not_covered(plan, out->sites, error)) {
            return false;
        }
    }

    finish_diagnostics(&out->diagnostics);
    out->complete = out->entry_bound && plan.state_slot_known && derived &&
                    out->diagnostics.empty();
    return true;
}

// ---------------------------------------------------------------------------
// SEH4 prolog4/epilog4.
// ---------------------------------------------------------------------------

bool build_seh4_plan(const loader::PeImage& image,
                     const Seh4FramePlan& plan,
                     const EhEmitSeh4Input* input,
                     const WindowScan* scan,
                     const EhRecognitionManifest* recognition,
                     Seh4EmitPlan* out, std::string* error) {
    DiagnosticsFinisher finish_guard{&out->diagnostics};
    const guest_ea anchor = plan.frame_anchor_ea;
    out->frame_anchor_ea = anchor;
    out->frame_kind = plan.frame_kind;
    out->scope_table_ea = plan.scope_table_ea;
    out->shared_handler_ea = plan.shared_handler_ea;
    out->prolog_helper_ea = plan.prolog_helper_ea;
    out->drop_scope_table = true;
    out->shared_handler_terminate_if_entry = true;
    if (input != nullptr && input->function_entry_ea != 0) {
        out->entry_bound = true;
        out->function_entry_ea = input->function_entry_ea;
    } else {
        out->diagnostics.push_back(
            "eh_emit_entry_unbound: frame_anchor_ea=" + hex_ea(anchor));
    }
    for (const Seh4ScopePlan& scope : plan.scopes) {
        Seh4EmitScope emit;
        emit.index = scope.index;
        emit.record_ea = scope.record_ea;
        emit.kind = scope.kind;
        emit.filter_ea = scope.filter_ea;
        emit.handler_ea = scope.handler_ea;
        emit.disposition =
            (scope.kind == Seh4ScopeKind::Filtered || scope.filter_ea != 0)
                ? EhEmitScopeDisposition::FilteredTerminate
                : EhEmitScopeDisposition::CleanupCodeKeepIfNormalReachable;
        out->scopes.push_back(emit);
    }

    const WindowScan* windows = scan;
    const bool have_windows = windows != nullptr && windows->present;

    if (have_windows) {
        std::vector<std::pair<guest_ea, std::string>> known;
        for (const Seh4ScopePlan& scope : plan.scopes) {
            if (scope.filter_ea != 0) {
                known.emplace_back(scope.filter_ea, "SEH4 filter");
            }
            if (scope.handler_ea != 0) {
                known.emplace_back(scope.handler_ea, "SEH4 handler");
            }
        }
        if (plan.shared_handler_ea != 0) {
            known.emplace_back(plan.shared_handler_ea, "SEH4 shared handler");
        }
        if (!check_known_eas(*windows, known, error)) {
            return false;
        }
    }

    bool derived = false;
    if (plan.frame_kind != Seh4ScopeFrameKind::PrologueHelper) {
        out->diagnostics.push_back(
            "eh_emit_unsupported_frame_kind: frame_anchor_ea=" +
            hex_ea(anchor) + " kind=" +
            std::string(seh4_scope_frame_kind_name(plan.frame_kind)));
    } else if (recognition == nullptr) {
        out->diagnostics.push_back(
            "eh_emit_recognition_missing: frame_anchor_ea=" + hex_ea(anchor));
    } else {
        std::vector<const EhCandidate*> accepted;
        bool saw_any = false;
        for (const EhCandidate& candidate : recognition->candidates) {
            if (candidate.ea != anchor) {
                continue;
            }
            saw_any = true;
            if (candidate.kind != EhPatternKind::Seh4PrologueHelperCall) {
                continue;
            }
            if (candidate.status == EhCandidateStatus::PatternCandidate) {
                accepted.push_back(&candidate);
            }
        }
        if (accepted.empty()) {
            if (!saw_any) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_candidate_missing: "
                    "frame_anchor_ea=" +
                    hex_ea(anchor));
            } else {
                out->diagnostics.push_back(
                    "eh_emit_recognition_not_accepted: frame_anchor_ea=" +
                    hex_ea(anchor));
            }
            return true;
        }

        const std::array<const char*, 3> required_roles = {
            "prologue_frame_size_push", "scope_table_push",
            "prologue_helper_call"};
        std::map<std::string, std::set<guest_ea>> role_eas;
        for (const EhCandidate* candidate : accepted) {
            for (const EhInstructionEvidence& ev : candidate->evidence) {
                for (const char* role : required_roles) {
                    if (ev.role == role) {
                        role_eas[role].insert(ev.ea);
                    }
                }
            }
        }
        bool evidence_ok = true;
        for (const char* role : required_roles) {
            const auto& eas = role_eas[role];
            if (eas.empty()) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_evidence_missing: "
                    "frame_anchor_ea=" +
                    hex_ea(anchor) + " role=" + role);
                evidence_ok = false;
            } else if (eas.size() > 1) {
                out->diagnostics.push_back(
                    "eh_emit_recognition_evidence_ambiguous: "
                    "frame_anchor_ea=" +
                    hex_ea(anchor) + " role=" + role);
                evidence_ok = false;
            }
        }
        if (!evidence_ok) {
            return true;
        }
        const guest_ea frame_size_push_ea =
            *role_eas["prologue_frame_size_push"].begin();
        const guest_ea scope_table_push_ea =
            *role_eas["scope_table_push"].begin();
        const guest_ea helper_call_ea =
            *role_eas["prologue_helper_call"].begin();

        codegen::DecodedInsn size_push;
        codegen::DecodedInsn table_push;
        codegen::DecodedInsn helper_call;
        std::string detail;
        if (decode_at(image, frame_size_push_ea, 0, &size_push, &detail) !=
            DecodeStatus::Ok) {
            out->diagnostics.push_back(
                "eh_emit_prologue_decode_failed: frame_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(frame_size_push_ea) + " " +
                detail);
            return true;
        }
        detail.clear();
        if (decode_at(image, scope_table_push_ea, 0, &table_push, &detail) !=
            DecodeStatus::Ok) {
            out->diagnostics.push_back(
                "eh_emit_prologue_decode_failed: frame_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(scope_table_push_ea) + " " +
                detail);
            return true;
        }
        detail.clear();
        if (decode_at(image, helper_call_ea, 0, &helper_call, &detail) !=
            DecodeStatus::Ok) {
            out->diagnostics.push_back(
                "eh_emit_prologue_decode_failed: frame_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(helper_call_ea) + " " +
                detail);
            return true;
        }

        u32 frame_size = 0;
        if (!is_push_imm32(size_push, &frame_size)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_shape_mismatch: frame_anchor_ea=" +
                hex_ea(anchor) + " what=prologue_frame_size_push ea=" +
                hex_ea(frame_size_push_ea));
            return true;
        }
        u32 scope_table_imm = 0;
        if (!is_push_imm32_physical(table_push, &scope_table_imm)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_shape_mismatch: frame_anchor_ea=" +
                hex_ea(anchor) + " what=scope_table_push ea=" +
                hex_ea(scope_table_push_ea));
            return true;
        }
        bool scope_table_ok = true;
        if (plan.scope_table_ea == 0 || scope_table_imm != plan.scope_table_ea) {
            out->diagnostics.push_back(
                "eh_emit_scope_table_mismatch: frame_anchor_ea=" +
                hex_ea(anchor) + " pushed=" + hex_ea(scope_table_imm) +
                " plan_scope_table_ea=" + hex_ea(plan.scope_table_ea));
            scope_table_ok = false;
        }
        for (const EhCandidate* candidate : accepted) {
            if (candidate->has_scope_table_ea &&
                candidate->scope_table_ea != plan.scope_table_ea) {
                out->diagnostics.push_back(
                    "eh_emit_scope_table_mismatch: frame_anchor_ea=" +
                    hex_ea(anchor) + " candidate_scope_table_ea=" +
                    hex_ea(candidate->scope_table_ea));
                scope_table_ok = false;
            }
        }
        if (!scope_table_ok) {
            return true;
        }
        guest_ea helper_target = 0;
        if (!direct_call_target(helper_call, &helper_target)) {
            out->diagnostics.push_back(
                "eh_emit_prologue_shape_mismatch: frame_anchor_ea=" +
                hex_ea(anchor) + " what=prologue_helper_call ea=" +
                hex_ea(helper_call_ea));
            return true;
        }
        bool prolog_helper_ok = true;
        if (!plan.has_prolog_helper || plan.prolog_helper_ea == 0) {
            out->diagnostics.push_back(
                "eh_emit_prolog_helper_unavailable: frame_anchor_ea=" +
                hex_ea(anchor));
            prolog_helper_ok = false;
        } else if (helper_target != plan.prolog_helper_ea) {
            out->diagnostics.push_back(
                "eh_emit_prolog_helper_mismatch: frame_anchor_ea=" +
                hex_ea(anchor) + " call_target=" + hex_ea(helper_target) +
                " plan_prolog_helper_ea=" +
                hex_ea(plan.prolog_helper_ea));
            prolog_helper_ok = false;
        }
        for (const EhCandidate* candidate : accepted) {
            if (candidate->has_transfer_target &&
                candidate->transfer_target_ea != plan.prolog_helper_ea) {
                out->diagnostics.push_back(
                    "eh_emit_prolog_helper_mismatch: frame_anchor_ea=" +
                    hex_ea(anchor) + " candidate_target=" +
                    hex_ea(candidate->transfer_target_ea));
                prolog_helper_ok = false;
            }
        }
        if (!prolog_helper_ok) {
            return true;
        }

        out->frame_size_known = true;
        out->frame_size = frame_size;

        auto add_site = [&out](guest_ea ea, EhEmitSiteKind kind,
                               EhEmitAction action) {
            EhEmitSite site;
            site.ea = ea;
            site.kind = kind;
            site.action = action;
            out->sites.push_back(site);
        };
        add_site(frame_size_push_ea, EhEmitSiteKind::PrologueFrameSizePush,
                 EhEmitAction::DropStructure);
        add_site(scope_table_push_ea, EhEmitSiteKind::PrologueScopeTablePush,
                 EhEmitAction::DropStructure);
        add_site(helper_call_ea, EhEmitSiteKind::PrologueHelperCall,
                 EhEmitAction::ExpandFrame);

        if (!have_windows) {
            out->diagnostics.push_back(
                "eh_emit_windows_missing: frame_anchor_ea=" + hex_ea(anchor));
        } else {
            std::set<guest_ea> epilogue_helpers;
            for (const EhHelperFact& helper : recognition->fs_helpers) {
                if (helper.returns && helper.has_fs0_write &&
                    !helper.has_fs0_read) {
                    epilogue_helpers.insert(helper.ea);
                }
            }
            std::vector<std::size_t> epilogue_calls;
            std::vector<guest_ea> fs_accesses;
            for (std::size_t i = 0; i < windows->insns.size(); ++i) {
                const WindowInsn& item = windows->insns[i];
                if (fs0_use(item.insn) != Fs0Use::None) {
                    fs_accesses.push_back(item.ea);
                }
                guest_ea target = 0;
                if (direct_call_target(item.insn, &target) &&
                    epilogue_helpers.find(target) != epilogue_helpers.end()) {
                    epilogue_calls.push_back(i);
                }
            }
            if (epilogue_calls.empty()) {
                out->diagnostics.push_back(
                    "eh_emit_epilogue_unresolved: frame_anchor_ea=" +
                    hex_ea(anchor));
            } else if (epilogue_calls.size() > 1) {
                out->diagnostics.push_back(
                    "eh_emit_epilogue_ambiguous: frame_anchor_ea=" +
                    hex_ea(anchor));
            } else {
                const WindowInsn& call = windows->insns[epilogue_calls.front()];
                guest_ea target = 0;
                (void)direct_call_target(call.insn, &target);
                add_site(call.ea, EhEmitSiteKind::EpilogueHelperCall,
                         EhEmitAction::ExpandFrame);
                out->has_epilogue = true;
                out->epilogue_ea = call.ea;
                out->epilogue_helper_ea = target;
            }

            for (guest_ea ea : fs_accesses) {
                out->diagnostics.push_back(
                    "eh_emit_unclassified_fs0_access: frame_anchor_ea=" +
                    hex_ea(anchor) + " ea=" + hex_ea(ea));
            }
            for (const EhFs0Access& access : recognition->fs0_accesses) {
                const guest_ea ea = access.insn.ea;
                if (!in_windows(*windows, ea)) {
                    continue;
                }
                out->diagnostics.push_back(
                    "eh_emit_unclassified_fs0_access: frame_anchor_ea=" +
                    hex_ea(anchor) + " ea=" + hex_ea(ea));
            }
        }

        sort_sites(&out->sites);
        derived = true;

        if (out->entry_bound) {
            for (const EhEmitSite& site : out->sites) {
                if (site.ea != out->function_entry_ea) {
                    continue;
                }
                // The documented prolog4 entry sequence starts with
                // `push frame_size; push scope_table`; only those prologue
                // pushes may coincide with the entry EA.
                if (site.kind == EhEmitSiteKind::PrologueFrameSizePush ||
                    site.kind == EhEmitSiteKind::PrologueScopeTablePush) {
                    continue;
                }
                if (error != nullptr) {
                    *error = "Drop/Expand site " + hex_ea(site.ea) +
                             " equals the bound function entry";
                }
                return false;
            }
        }
        if (have_windows &&
            !check_sites_in_windows(*windows, out->sites, error)) {
            return false;
        }
    }

    finish_diagnostics(&out->diagnostics);
    out->complete =
        out->entry_bound && derived && out->diagnostics.empty();
    return true;
}

}  // namespace

bool build_eh_emit_manifest(const loader::PeImage& image,
                            const EhPlanManifest& plans,
                            const EhEmitInputs& inputs,
                            EhEmitManifest* out, std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "out is null";
        }
        return false;
    }
    auto fail = [out, error](const std::string& message) {
        out->functions.clear();
        out->seh4_frames.clear();
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };

    // Unique plan anchors per family.
    std::map<guest_ea, std::size_t> cxx_plan_by_anchor;
    for (std::size_t i = 0; i < plans.functions.size(); ++i) {
        const guest_ea anchor = plans.functions[i].owner_candidate_anchor_ea;
        if (!cxx_plan_by_anchor.emplace(anchor, i).second) {
            return fail("duplicate C++ EH plan owner_candidate_anchor_ea " +
                        hex_ea(anchor));
        }
    }
    std::map<guest_ea, std::size_t> seh4_plan_by_anchor;
    for (std::size_t i = 0; i < plans.seh4_frames.size(); ++i) {
        const guest_ea anchor = plans.seh4_frames[i].frame_anchor_ea;
        if (!seh4_plan_by_anchor.emplace(anchor, i).second) {
            return fail("duplicate SEH4 frame plan frame_anchor_ea " +
                        hex_ea(anchor));
        }
    }

    // Explicit inputs: unique anchors, present in the matching family.
    std::map<guest_ea, const EhEmitOwnerInput*> cxx_inputs;
    for (const EhEmitOwnerInput& input : inputs.cxx_inputs) {
        if (cxx_inputs.find(input.owner_candidate_anchor_ea) !=
            cxx_inputs.end()) {
            return fail("duplicate C++ EH owner input anchor " +
                        hex_ea(input.owner_candidate_anchor_ea));
        }
        if (cxx_plan_by_anchor.find(input.owner_candidate_anchor_ea) ==
            cxx_plan_by_anchor.end()) {
            if (seh4_plan_by_anchor.find(input.owner_candidate_anchor_ea) !=
                seh4_plan_by_anchor.end()) {
                return fail("SEH4 frame anchor " +
                            hex_ea(input.owner_candidate_anchor_ea) +
                            " passed as a C++ EH owner input");
            }
            return fail("C++ EH owner input anchor " +
                        hex_ea(input.owner_candidate_anchor_ea) +
                        " is not present in plans.functions");
        }
        cxx_inputs.emplace(input.owner_candidate_anchor_ea, &input);
    }
    std::map<guest_ea, const EhEmitSeh4Input*> seh4_inputs;
    for (const EhEmitSeh4Input& input : inputs.seh4_inputs) {
        if (seh4_inputs.find(input.frame_anchor_ea) != seh4_inputs.end()) {
            return fail("duplicate SEH4 frame input anchor " +
                        hex_ea(input.frame_anchor_ea));
        }
        if (seh4_plan_by_anchor.find(input.frame_anchor_ea) ==
            seh4_plan_by_anchor.end()) {
            if (cxx_plan_by_anchor.find(input.frame_anchor_ea) !=
                cxx_plan_by_anchor.end()) {
                return fail("C++ EH owner anchor " +
                            hex_ea(input.frame_anchor_ea) +
                            " passed as a SEH4 frame input");
            }
            return fail("SEH4 frame input anchor " +
                        hex_ea(input.frame_anchor_ea) +
                        " is not present in plans.seh4_frames");
        }
        seh4_inputs.emplace(input.frame_anchor_ea, &input);
    }

    // The same function entry cannot be bound to both families.
    {
        std::map<guest_ea, int> entry_family;  // 1 = C++ EH, 2 = SEH4
        for (const EhEmitOwnerInput& input : inputs.cxx_inputs) {
            if (input.function_entry_ea == 0) {
                continue;
            }
            const auto ins =
                entry_family.emplace(input.function_entry_ea, 1);
            if (!ins.second && ins.first->second != 1) {
                return fail("function entry " +
                            hex_ea(input.function_entry_ea) +
                            " is bound to both C++ EH and SEH4");
            }
        }
        for (const EhEmitSeh4Input& input : inputs.seh4_inputs) {
            if (input.function_entry_ea == 0) {
                continue;
            }
            const auto it = entry_family.find(input.function_entry_ea);
            if (it != entry_family.end() && it->second != 2) {
                return fail("function entry " +
                            hex_ea(input.function_entry_ea) +
                            " is bound to both C++ EH and SEH4");
            }
            entry_family.emplace(input.function_entry_ea, 2);
        }
    }

    // Validate/decode all supplied windows up front (hard errors).
    std::map<guest_ea, WindowScan> cxx_scans;
    for (const EhEmitOwnerInput& input : inputs.cxx_inputs) {
        WindowScan scan;
        std::string window_error;
        if (!scan_windows(image, input.normal_windows, &scan, &window_error)) {
            return fail("owner " +
                        hex_ea(input.owner_candidate_anchor_ea) + ": " +
                        window_error);
        }
        cxx_scans.emplace(input.owner_candidate_anchor_ea, std::move(scan));
    }
    std::map<guest_ea, WindowScan> seh4_scans;
    for (const EhEmitSeh4Input& input : inputs.seh4_inputs) {
        WindowScan scan;
        std::string window_error;
        if (!scan_windows(image, input.normal_windows, &scan, &window_error)) {
            return fail("frame " + hex_ea(input.frame_anchor_ea) + ": " +
                        window_error);
        }
        seh4_scans.emplace(input.frame_anchor_ea, std::move(scan));
    }

    EhEmitManifest work;
    work.functions.reserve(plans.functions.size());
    for (const EhFunctionPlan& plan : plans.functions) {
        const EhEmitOwnerInput* input = nullptr;
        const WindowScan* scan = nullptr;
        const auto input_it = cxx_inputs.find(plan.owner_candidate_anchor_ea);
        if (input_it != cxx_inputs.end()) {
            input = input_it->second;
            const auto scan_it = cxx_scans.find(plan.owner_candidate_anchor_ea);
            if (scan_it != cxx_scans.end()) {
                scan = &scan_it->second;
            }
        }
        EhEmitPlan emit;
        std::string hard_error;
        if (!build_cxx_plan(image, plan, input, scan, inputs.recognition,
                            &emit, &hard_error)) {
            return fail("owner " +
                        hex_ea(plan.owner_candidate_anchor_ea) + ": " +
                        hard_error);
        }
        work.functions.push_back(std::move(emit));
    }
    work.seh4_frames.reserve(plans.seh4_frames.size());
    for (const Seh4FramePlan& plan : plans.seh4_frames) {
        const EhEmitSeh4Input* input = nullptr;
        const WindowScan* scan = nullptr;
        const auto input_it = seh4_inputs.find(plan.frame_anchor_ea);
        if (input_it != seh4_inputs.end()) {
            input = input_it->second;
            const auto scan_it = seh4_scans.find(plan.frame_anchor_ea);
            if (scan_it != seh4_scans.end()) {
                scan = &scan_it->second;
            }
        }
        Seh4EmitPlan emit;
        std::string hard_error;
        if (!build_seh4_plan(image, plan, input, scan, inputs.recognition,
                             &emit, &hard_error)) {
            return fail("frame " + hex_ea(plan.frame_anchor_ea) + ": " +
                        hard_error);
        }
        work.seh4_frames.push_back(std::move(emit));
    }

    *out = std::move(work);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

}  // namespace age::engine::eh
