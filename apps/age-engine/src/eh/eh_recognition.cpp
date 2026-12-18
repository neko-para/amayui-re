// Module 06 C++ EH + SEH4 recognition first slice (E1/S0-1 precursor).
//
// This file consumes the 01 parsed PE image and the 03 normalized decoder. It
// does not read `.c`, `.lst`, AOT closure, known roots, names, hashes, or pins,
// and it does not modify the image. The linear decode sweep follows the
// 02/03 raw-backed executable-span discipline. 02 EH windows/ownership do not
// exist yet, so this is pattern recognition and a manifest, not an E1
// EhFunctionPlan: no function extent, owner/parent/alias, FuncInfo/TryBlockMap
// parsing, try-function identification, lowering, or runtime is produced.

#include "eh/eh_recognition.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "codegen/ir.h"

namespace age::engine::eh {
namespace {

using codegen::BranchKind;
using codegen::DecodedInsn;
using codegen::Gpr32;
using codegen::Op;
using codegen::Operand;
using codegen::OperandKind;
using codegen::Reg;
using codegen::RegClass;
using codegen::SegOverride;

constexpr u32 kFuncInfoMagic = 0x19930522u;
// A registration prologue can contain a GS cookie and several saves; keep the
// window bounded but comfortably above the observed 8-20 instruction shape.
constexpr std::size_t kPrologueWindow = 64;
// Helper bodies stop at the first ret; the bound only protects against a bad
// target that never returns.
constexpr std::size_t kHelperScanLimit = 128;

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

struct EaLocation {
    const loader::PeSection* section = nullptr;
    u32 section_index = 0;
    u32 rva = 0;
};

enum class EaSectionResult { Ok, OutsideImage, NotInSection };

EaSectionResult locate_section(const loader::PeImage& image, guest_ea ea,
                               EaLocation* out) {
    if (ea < image.image_base) {
        return EaSectionResult::OutsideImage;
    }
    const u64 rva64 = static_cast<u64>(ea) - image.image_base;
    if (rva64 >= static_cast<u64>(image.size_of_image) || rva64 > 0xFFFFFFFFull) {
        return EaSectionResult::OutsideImage;
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) {
        return EaSectionResult::NotInSection;
    }
    if (out != nullptr) {
        out->section = section;
        out->section_index =
            static_cast<u32>(section - image.sections.data());
        out->rva = rva;
    }
    return EaSectionResult::Ok;
}

bool raw_backed(const loader::PeImage& image, const EaLocation& loc) {
    if (loc.section == nullptr) {
        return false;
    }
    const u32 span = std::min<u32>(loc.section->vsize, loc.section->raw_size);
    if (loc.rva < loc.section->va) {
        return false;
    }
    const u32 offset_in = loc.rva - loc.section->va;
    if (offset_in >= span) {
        return false;
    }
    const u64 file_offset =
        static_cast<u64>(loc.section->raw_offset) + offset_in;
    return file_offset < image.bytes.size();
}

// Raw-backed bytes available at an EA, limited by the section's raw-backed
// span and the file bytes actually present.
bool raw_view_at(const loader::PeImage& image, guest_ea ea, EaLocation* out,
                 std::size_t* file_offset, std::size_t* available) {
    EaLocation loc;
    if (locate_section(image, ea, &loc) != EaSectionResult::Ok) {
        return false;
    }
    if (!raw_backed(image, loc)) {
        return false;
    }
    const u32 span = std::min<u32>(loc.section->vsize, loc.section->raw_size);
    const u32 offset_in = loc.rva - loc.section->va;
    const u64 file = static_cast<u64>(loc.section->raw_offset) + offset_in;
    const u64 avail =
        std::min<u64>(static_cast<u64>(span) - offset_in,
                      static_cast<u64>(image.bytes.size()) - file);
    if (out != nullptr) {
        *out = loc;
    }
    if (file_offset != nullptr) {
        *file_offset = static_cast<std::size_t>(file);
    }
    if (available != nullptr) {
        *available = static_cast<std::size_t>(avail);
    }
    return true;
}

enum class ExecClass { Ok, OutsideImage, NotInSection, NotExecutable };
enum class DataClass { Ok, OutsideImage, NotInSection, NotRawBacked };

ExecClass classify_exec(const loader::PeImage& image, guest_ea ea,
                        EaLocation* out = nullptr) {
    EaLocation loc;
    const EaSectionResult r = locate_section(image, ea, &loc);
    if (r == EaSectionResult::OutsideImage) {
        return ExecClass::OutsideImage;
    }
    if (r == EaSectionResult::NotInSection) {
        return ExecClass::NotInSection;
    }
    if (!loc.section->executable()) {
        return ExecClass::NotExecutable;
    }
    if (out != nullptr) {
        *out = loc;
    }
    return ExecClass::Ok;
}

DataClass classify_data(const loader::PeImage& image, guest_ea ea,
                        EaLocation* out = nullptr) {
    EaLocation loc;
    const EaSectionResult r = locate_section(image, ea, &loc);
    if (r == EaSectionResult::OutsideImage) {
        return DataClass::OutsideImage;
    }
    if (r == EaSectionResult::NotInSection) {
        return DataClass::NotInSection;
    }
    if (!raw_backed(image, loc)) {
        return DataClass::NotRawBacked;
    }
    if (out != nullptr) {
        *out = loc;
    }
    return DataClass::Ok;
}

bool read_u32(const loader::PeImage& image, guest_ea ea, u32* value) {
    EaLocation loc;
    if (classify_data(image, ea, &loc) != DataClass::Ok) {
        return false;
    }
    const u32 span = std::min<u32>(loc.section->vsize, loc.section->raw_size);
    const u32 offset_in = loc.rva - loc.section->va;
    const u64 file = static_cast<u64>(loc.section->raw_offset) + offset_in;
    const u64 avail =
        std::min<u64>(static_cast<u64>(span) - offset_in,
                      static_cast<u64>(image.bytes.size()) - file);
    if (avail < 4) {
        return false;
    }
    std::memcpy(value, image.bytes.data() + static_cast<std::size_t>(file), 4);
    return true;
}

bool is_direct_call(const DecodedInsn& insn) {
    // The S0a normalized table has no Op::Call; direct call is the decoded
    // direct-branch fact plus the decoder's mnemonic (same rule as 02 S2).
    return insn.branch == BranchKind::Direct &&
           insn.op == Op::Unclassified && insn.mnemonic == "call";
}

bool is_direct_jmp(const DecodedInsn& insn) {
    return insn.branch == BranchKind::Direct && insn.op == Op::Jmp &&
           insn.branch_target.has_value();
}

bool is_push_imm32(const DecodedInsn& insn, u32* value) {
    if (insn.op != Op::Push || insn.operand_count < 1) {
        return false;
    }
    const Operand& op = insn.operands[0];
    if (op.kind != OperandKind::Imm || op.imm_relative || op.width_bits != 32) {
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

bool is_push_imm32_physical(const DecodedInsn& insn, u32* value) {
    if (!is_push_imm32(insn, value)) {
        return false;
    }
    return insn.operands[0].imm_width_bits == 32;
}

bool is_push_reg32(const DecodedInsn& insn) {
    if (insn.op != Op::Push || insn.operand_count < 1) {
        return false;
    }
    const Operand& op = insn.operands[0];
    return op.kind == OperandKind::Reg && op.reg.cls == RegClass::Gpr32 &&
           op.width_bits == 32;
}

bool is_push_eax(const DecodedInsn& insn) {
    if (insn.op != Op::Push || insn.operand_count < 1) {
        return false;
    }
    const Operand& op = insn.operands[0];
    return op.kind == OperandKind::Reg && op.reg.cls == RegClass::Gpr32 &&
           op.reg.index == static_cast<u8>(Gpr32::Eax) && op.width_bits == 32;
}

bool is_mov_eax_imm32(const DecodedInsn& insn, u32* imm) {
    if (insn.op != Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Eax) || dst.width_bits != 32) {
        return false;
    }
    if (src.kind != OperandKind::Imm || src.imm_relative ||
        src.width_bits != 32 || src.imm_width_bits != 32) {
        return false;
    }
    if (imm != nullptr) {
        *imm = static_cast<u32>(src.imm);
    }
    return true;
}

bool is_push_minus_one(const DecodedInsn& insn) {
    u32 value = 0;
    return is_push_imm32(insn, &value) && value == 0xFFFFFFFFu;
}

bool is_push_minus_two(const DecodedInsn& insn) {
    u32 value = 0;
    return is_push_imm32(insn, &value) && value == 0xFFFFFFFEu;
}

bool is_fs0_mem_operand(const Operand& op) {
    if (op.kind != OperandKind::Mem) {
        return false;
    }
    const codegen::MemOperand& mem = op.mem;
    if (mem.segment != SegOverride::Fs) {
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

// Whether the visible operand at `operand_index` is an fs:[0] access; `kind`
// classifies it only for Mov/Push/Pop. Other read-modify-write forms stay
// "Other" rather than guessing semantics.
bool fs0_access_at(const DecodedInsn& insn, u8 operand_index,
                   EhFsAccessKind* kind) {
    if (operand_index >= insn.operand_count ||
        !is_fs0_mem_operand(insn.operands[operand_index])) {
        return false;
    }
    switch (insn.op) {
        case Op::Mov:
            if (operand_index == 0) {
                *kind = EhFsAccessKind::Write;
                return true;
            }
            if (operand_index == 1) {
                *kind = EhFsAccessKind::Read;
                return true;
            }
            break;
        case Op::Push:
            *kind = EhFsAccessKind::Read;
            return true;
        case Op::Pop:
            *kind = EhFsAccessKind::Write;
            return true;
        case Op::Lea:
            return false;  // address computation, not a memory access
        default:
            *kind = EhFsAccessKind::Other;
            return true;
    }
    *kind = EhFsAccessKind::Other;
    return true;
}

bool is_fs0_read(const DecodedInsn& insn) {
    for (u8 i = 0; i < insn.operand_count; ++i) {
        EhFsAccessKind kind = EhFsAccessKind::Other;
        if (fs0_access_at(insn, i, &kind) && kind == EhFsAccessKind::Read) {
            return true;
        }
    }
    return false;
}

bool is_fs0_write(const DecodedInsn& insn) {
    for (u8 i = 0; i < insn.operand_count; ++i) {
        EhFsAccessKind kind = EhFsAccessKind::Other;
        if (fs0_access_at(insn, i, &kind) && kind == EhFsAccessKind::Write) {
            return true;
        }
    }
    return false;
}

EhInstructionEvidence make_evidence(const DecodedInsn& insn,
                                    const loader::PeImage& image,
                                    const loader::PeSection* section,
                                    u32 section_index, std::string role) {
    EhInstructionEvidence ev;
    ev.ea = insn.ea;
    ev.rva = static_cast<u32>(insn.ea - image.image_base);
    ev.section_index = section_index;
    if (section != nullptr) {
        ev.section_name = section->name;
    }
    ev.role = std::move(role);
    ev.mnemonic = insn.mnemonic;
    ev.length = insn.length;
    ev.byte_count = std::min<u8>(insn.length, 15);
    std::copy_n(insn.raw.begin(), ev.byte_count, ev.bytes.begin());
    if (insn.branch_target.has_value()) {
        ev.has_target = true;
        ev.target_ea = *insn.branch_target;
    }
    for (u8 i = 0; i < insn.operand_count; ++i) {
        const Operand& op = insn.operands[i];
        if (op.kind == OperandKind::Imm && !op.imm_relative) {
            ev.has_immediate = true;
            ev.immediate = op.imm;
            break;
        }
    }
    return ev;
}

struct SectionScan {
    const loader::PeSection* section = nullptr;
    u32 section_index = 0;
    std::vector<DecodedInsn> insns;
};

struct SweepCounts {
    std::size_t executable_sections_scanned = 0;
    std::size_t instructions_decoded = 0;
    std::size_t decode_failures = 0;
    std::size_t resync_bytes = 0;
};

bool decode_sections(const loader::PeImage& image,
                     std::vector<SectionScan>* out, SweepCounts* counts,
                     std::string* error) {
    for (std::size_t section_index = 0; section_index < image.sections.size();
         ++section_index) {
        const loader::PeSection& section = image.sections[section_index];
        if (!section.executable()) {
            continue;
        }
        ++counts->executable_sections_scanned;

        u64 span = std::min<u64>(section.vsize, section.raw_size);
        if (section.raw_offset >= image.bytes.size() || span == 0) {
            continue;
        }
        span = std::min<u64>(span, image.bytes.size() - section.raw_offset);

        const u64 span_end = static_cast<u64>(section.va) + span;
        if (span_end >= 0x100000000ull ||
            static_cast<u64>(image.image_base) + span_end >
                0x100000000ull) {
            return fail(error, "executable section " + section.name +
                                   " spans outside the 32-bit guest address "
                                   "space");
        }

        SectionScan scan;
        scan.section = &section;
        scan.section_index = static_cast<u32>(section_index);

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
                ++counts->decode_failures;
                ++counts->resync_bytes;
                ++cursor;
                continue;
            }
            const DecodedInsn& insn = *decoded.insn;
            ++counts->instructions_decoded;
            scan.insns.push_back(insn);
            cursor += insn.length;
        }
        out->push_back(std::move(scan));
    }
    return true;
}

bool decode_one_at(const loader::PeImage& image, guest_ea ea,
                   DecodedInsn* out) {
    EaLocation loc;
    std::size_t file_offset = 0;
    std::size_t available = 0;
    if (!raw_view_at(image, ea, &loc, &file_offset, &available)) {
        return false;
    }
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(image.bytes.data() + file_offset, available), ea);
    if (!decoded.ok()) {
        return false;
    }
    *out = *decoded.insn;
    return true;
}

struct HelperInfo {
    bool executable = false;
    bool returns = false;
    bool has_fs0_read = false;
    bool has_fs0_write = false;
    bool starts_with_push_imm32 = false;
    bool starts_with_push_reg32 = false;
    bool starts_with_push_eax = false;
    u32 first_push_imm32 = 0;
    std::size_t instructions_decoded = 0;
    std::vector<EhInstructionEvidence> evidence;
};

HelperInfo analyze_helper(const loader::PeImage& image, guest_ea target) {
    HelperInfo info;
    EaLocation loc;
    if (classify_exec(image, target, &loc) != ExecClass::Ok) {
        return info;
    }
    info.executable = true;

    std::size_t file_offset = 0;
    std::size_t available = 0;
    if (!raw_view_at(image, target, &loc, &file_offset, &available)) {
        return info;
    }

    guest_ea cursor = target;
    std::size_t remaining = available;
    std::size_t file = file_offset;
    bool first = true;
    while (remaining > 0 && info.instructions_decoded < kHelperScanLimit) {
        const codegen::DecodeResult decoded = codegen::decode_instruction(
            std::span<const u8>(image.bytes.data() + file, remaining), cursor);
        if (!decoded.ok()) {
            break;
        }
        const DecodedInsn& insn = *decoded.insn;
        ++info.instructions_decoded;

        if (first) {
            u32 imm = 0;
            if (is_push_imm32_physical(insn, &imm)) {
                info.starts_with_push_imm32 = true;
                info.first_push_imm32 = imm;
                info.evidence.push_back(
                    make_evidence(insn, image, loc.section, loc.section_index,
                                  "helper_first_push"));
            } else if (is_push_reg32(insn)) {
                info.starts_with_push_reg32 = true;
                if (is_push_eax(insn)) {
                    info.starts_with_push_eax = true;
                }
                info.evidence.push_back(
                    make_evidence(insn, image, loc.section, loc.section_index,
                                  "helper_first_push"));
            }
            first = false;
        }

        for (u8 i = 0; i < insn.operand_count; ++i) {
            EhFsAccessKind kind = EhFsAccessKind::Other;
            if (!fs0_access_at(insn, i, &kind)) {
                continue;
            }
            if (kind == EhFsAccessKind::Read) {
                info.has_fs0_read = true;
                info.evidence.push_back(
                    make_evidence(insn, image, loc.section, loc.section_index,
                                  "helper_fs0_read"));
            } else if (kind == EhFsAccessKind::Write) {
                info.has_fs0_write = true;
                info.evidence.push_back(
                    make_evidence(insn, image, loc.section, loc.section_index,
                                  "helper_fs0_write"));
            }
        }

        if (insn.op == Op::Ret) {
            info.returns = true;
            break;
        }
        if (insn.op == Op::Jmp) {
            // Tail jump or indirect transfer: no local ret in this pattern
            // body. Do not follow it; helper classification only uses body
            // evidence.
            break;
        }

        cursor += insn.length;
        file += insn.length;
        remaining -= insn.length;
    }
    return info;
}

using SlotMap = std::map<guest_ea, const loader::ImportSlot*>;

bool import_name_is_handler(std::string_view name) {
    return name.find("CxxFrameHandler") != std::string_view::npos;
}

// Resolve an absolute-memory branch operand (e.g. `jmp dword ptr [0x402300]`)
// to an 01 import slot, when the operand has no base/index and is not an fs
// segment access.
bool resolve_import_mem(const loader::PeImage& image,
                        const std::map<guest_ea, const loader::ImportSlot*>& slots,
                        const DecodedInsn& insn,
                        const loader::ImportSlot** out_slot) {
    if (insn.operand_count < 1 || insn.operands[0].kind != OperandKind::Mem) {
        return false;
    }
    const codegen::MemOperand& mem = insn.operands[0].mem;
    if (mem.segment == SegOverride::Fs || mem.has_base || mem.has_index ||
        !mem.has_disp) {
        return false;
    }
    if (mem.disp < 0 || mem.disp > 0xFFFFFFFFll) {
        return false;
    }
    const guest_ea slot_ea = static_cast<guest_ea>(mem.disp);
    const auto it = slots.find(slot_ea);
    if (it == slots.end()) {
        return false;
    }
    if (out_slot != nullptr) {
        *out_slot = it->second;
    }
    return true;
}

// When a direct stub target is itself a one-instruction import thunk
// (`jmp dword ptr [<slot>]`), resolve that target to the 01 import slot.
bool resolve_handler_import_thunk(
    const loader::PeImage& image,
    const std::map<guest_ea, const loader::ImportSlot*>& slots,
    guest_ea target, const loader::ImportSlot** out_slot) {
    DecodedInsn insn;
    if (!decode_one_at(image, target, &insn)) {
        return false;
    }
    if (insn.op != Op::Jmp || insn.branch != BranchKind::IndirectMem) {
        return false;
    }
    const loader::ImportSlot* slot = nullptr;
    if (!resolve_import_mem(image, slots, insn, &slot) || slot == nullptr) {
        return false;
    }
    if (!import_name_is_handler(slot->key.name)) {
        return false;
    }
    if (out_slot != nullptr) {
        *out_slot = slot;
    }
    return true;
}

void set_import_fields(EhCandidate* candidate,
                       const loader::ImportSlot* slot) {
    if (slot == nullptr) {
        return;
    }
    candidate->has_import_slot = true;
    candidate->import_slot_ea = slot->slot_ea;
    candidate->import_dll = slot->dll_name;
    candidate->import_symbol = slot->key.by_ordinal
                                   ? std::string("#") +
                                         std::to_string(slot->key.ordinal)
                                   : slot->key.name;
    candidate->resolved_via_import =
        slot->key.by_ordinal ? false : import_name_is_handler(slot->key.name);
}

std::string rejection_reason_text(EhRejectionReason reason,
                                  const std::string& detail) {
    const char* name = eh_rejection_reason_name(reason);
    if (detail.empty()) {
        return name;
    }
    return std::string(name) + ": " + detail;
}

void sort_and_dedup_evidence(std::vector<EhInstructionEvidence>* evidence) {
    std::sort(evidence->begin(), evidence->end(),
              [](const EhInstructionEvidence& a,
                 const EhInstructionEvidence& b) {
                  if (a.ea != b.ea) {
                      return a.ea < b.ea;
                  }
                  return a.role < b.role;
              });
    evidence->erase(
        std::unique(evidence->begin(), evidence->end(),
                    [](const EhInstructionEvidence& a,
                       const EhInstructionEvidence& b) {
                        return a.ea == b.ea && a.role == b.role;
                    }),
        evidence->end());
}

void take_missing_fields(EhCandidate* dst, const EhCandidate& src) {
    if (!dst->has_transfer_target && src.has_transfer_target) {
        dst->has_transfer_target = true;
        dst->transfer_target_ea = src.transfer_target_ea;
    }
    if (!dst->has_handler_ea && src.has_handler_ea) {
        dst->has_handler_ea = true;
        dst->handler_ea = src.handler_ea;
    }
    if (!dst->has_scope_table_ea && src.has_scope_table_ea) {
        dst->has_scope_table_ea = true;
        dst->scope_table_ea = src.scope_table_ea;
    }
    if (!dst->has_funcinfo_ea && src.has_funcinfo_ea) {
        dst->has_funcinfo_ea = true;
        dst->funcinfo_ea = src.funcinfo_ea;
    }
    if (!dst->has_import_slot && src.has_import_slot) {
        dst->has_import_slot = true;
        dst->import_slot_ea = src.import_slot_ea;
        dst->import_dll = src.import_dll;
        dst->import_symbol = src.import_symbol;
        dst->resolved_via_import = src.resolved_via_import;
    }
    if (dst->description.empty()) {
        dst->description = src.description;
    }
    if (dst->reason.empty()) {
        dst->reason = src.reason;
    }
    if (dst->rejection == EhRejectionReason::None) {
        dst->rejection = src.rejection;
    }
}

int status_rank(EhCandidateStatus status) {
    switch (status) {
        case EhCandidateStatus::PatternCandidate:
            return 2;
        case EhCandidateStatus::Uncertain:
            return 1;
        case EhCandidateStatus::Rejected:
            return 0;
    }
    return 0;
}

void merge_candidate(std::map<guest_ea, EhCandidate>* by_ea,
                     EhCandidate candidate) {
    auto it = by_ea->find(candidate.ea);
    if (it == by_ea->end()) {
        sort_and_dedup_evidence(&candidate.evidence);
        by_ea->emplace(candidate.ea, std::move(candidate));
        return;
    }
    EhCandidate& existing = it->second;
    std::vector<EhInstructionEvidence> merged = existing.evidence;
    merged.insert(merged.end(), candidate.evidence.begin(),
                  candidate.evidence.end());
    sort_and_dedup_evidence(&merged);

    const bool incoming_wins =
        status_rank(candidate.status) > status_rank(existing.status);
    if (incoming_wins) {
        take_missing_fields(&candidate, existing);
        candidate.evidence = std::move(merged);
        existing = std::move(candidate);
    } else {
        take_missing_fields(&existing, candidate);
        existing.evidence = std::move(merged);
    }
}

struct HandlerSecondInfo {
    bool signature = false;
    bool direct_jmp = false;
    guest_ea direct_target = 0;
    bool import_jmp = false;
    const loader::ImportSlot* import_slot = nullptr;
};

HandlerSecondInfo classify_handler_second(
    const loader::PeImage& image,
    const std::map<guest_ea, const loader::ImportSlot*>& slots,
    const DecodedInsn& insn) {
    HandlerSecondInfo info;
    if (is_direct_jmp(insn)) {
        info.signature = true;
        info.direct_jmp = true;
        info.direct_target = *insn.branch_target;
        return info;
    }
    if (insn.op == Op::Jmp && insn.branch == BranchKind::IndirectMem) {
        const loader::ImportSlot* slot = nullptr;
        if (resolve_import_mem(image, slots, insn, &slot) && slot != nullptr) {
            info.signature = true;
            info.import_jmp = true;
            info.import_slot = slot;
        }
    }
    return info;
}

EhRejectionReason exec_rejection(ExecClass cls, EhRejectionReason outside,
                                 EhRejectionReason not_in_section,
                                 EhRejectionReason not_executable) {
    switch (cls) {
        case ExecClass::OutsideImage:
            return outside;
        case ExecClass::NotInSection:
            return not_in_section;
        case ExecClass::NotExecutable:
            return not_executable;
        case ExecClass::Ok:
            return EhRejectionReason::None;
    }
    return outside;
}

bool classify_handler_target(const loader::PeImage& image, guest_ea ea,
                             EhRejectionReason* reason) {
    const ExecClass cls = classify_exec(image, ea);
    if (cls == ExecClass::Ok) {
        return true;
    }
    *reason = exec_rejection(cls, EhRejectionReason::HandlerTargetOutsideImage,
                             EhRejectionReason::HandlerTargetNotInSection,
                             EhRejectionReason::HandlerTargetNotExecutable);
    return false;
}

bool classify_scope_table(const loader::PeImage& image, guest_ea ea,
                          EhRejectionReason* reason) {
    const DataClass cls = classify_data(image, ea);
    if (cls == DataClass::Ok) {
        return true;
    }
    switch (cls) {
        case DataClass::OutsideImage:
        case DataClass::NotInSection:
            *reason = EhRejectionReason::ScopeTableOutsideImage;
            break;
        case DataClass::NotRawBacked:
            *reason = EhRejectionReason::ScopeTableNotInRawBackedSection;
            break;
        case DataClass::Ok:
            break;
    }
    return false;
}

// Find the first fs:[0] write after `start` within the prologue window. A
// ret/unconditional jmp ends the candidate window.
std::size_t find_fs0_write(const std::vector<DecodedInsn>& insns,
                           std::size_t start, std::size_t limit) {
    for (std::size_t j = start; j < insns.size() && j < limit; ++j) {
        if (is_fs0_write(insns[j])) {
            return j;
        }
        if (insns[j].op == Op::Ret) {
            return insns.size();
        }
        if (insns[j].op == Op::Jmp && insns[j].branch == BranchKind::Direct) {
            return insns.size();
        }
    }
    return insns.size();
}

}  // namespace

const char* eh_pattern_kind_name(EhPatternKind kind) noexcept {
    switch (kind) {
        case EhPatternKind::HandlerStub: return "handler_stub";
        case EhPatternKind::CppEhStandardPrologue: return "cpp_eh_standard_prologue";
        case EhPatternKind::CppEhPrologueHelperCall: return "cpp_eh_prologue_helper_call";
        case EhPatternKind::Seh4PrologueHelperCall: return "seh4_prologue_helper_call";
        case EhPatternKind::Seh4InlinePrologue: return "seh4_inline_prologue";
        case EhPatternKind::EpilogueHelperCall: return "epilogue_helper_call";
    }
    return "unknown";
}

const char* eh_candidate_status_name(EhCandidateStatus status) noexcept {
    switch (status) {
        case EhCandidateStatus::PatternCandidate: return "pattern_candidate";
        case EhCandidateStatus::Uncertain: return "uncertain";
        case EhCandidateStatus::Rejected: return "rejected";
    }
    return "unknown";
}

const char* eh_rejection_reason_name(EhRejectionReason reason) noexcept {
    switch (reason) {
        case EhRejectionReason::None: return "none";
        case EhRejectionReason::FuncInfoOutsideImage: return "function_info_outside_image";
        case EhRejectionReason::FuncInfoNotInRawBackedSection: return "function_info_not_raw_backed";
        case EhRejectionReason::FuncInfoMagicMissing: return "function_info_magic_missing";
        case EhRejectionReason::JmpTargetOutsideImage: return "jmp_target_outside_image";
        case EhRejectionReason::JmpTargetNotInSection: return "jmp_target_not_in_section";
        case EhRejectionReason::JmpTargetNotExecutable: return "jmp_target_not_executable";
        case EhRejectionReason::ImportNotHandlerSymbol: return "import_not_handler_symbol";
        case EhRejectionReason::HandlerTargetOutsideImage: return "handler_target_outside_image";
        case EhRejectionReason::HandlerTargetNotInSection: return "handler_target_not_in_section";
        case EhRejectionReason::HandlerTargetNotExecutable: return "handler_target_not_executable";
        case EhRejectionReason::ScopeTableOutsideImage: return "scope_table_outside_image";
        case EhRejectionReason::ScopeTableNotInRawBackedSection: return "scope_table_not_raw_backed";
        case EhRejectionReason::HelperTargetOutsideImage: return "helper_target_outside_image";
        case EhRejectionReason::HelperTargetNotInSection: return "helper_target_not_in_section";
        case EhRejectionReason::HelperTargetNotExecutable: return "helper_target_not_executable";
        case EhRejectionReason::HelperBodyNotFsPrologue: return "helper_body_not_fs_prologue";
        case EhRejectionReason::HelperBodyNotFsEpilogue: return "helper_body_not_fs_epilogue";
        case EhRejectionReason::MissingFs0Read: return "missing_fs0_read";
        case EhRejectionReason::MissingFs0Write: return "missing_fs0_write";
    }
    return "unknown";
}

const char* eh_fs_access_kind_name(EhFsAccessKind kind) noexcept {
    switch (kind) {
        case EhFsAccessKind::Read: return "read";
        case EhFsAccessKind::Write: return "write";
        case EhFsAccessKind::Other: return "other";
    }
    return "unknown";
}

bool recognize_eh_patterns(const loader::PeImage& image,
                           EhRecognitionManifest* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "EH recognition output pointer is null");
    }
    *out = EhRecognitionManifest{};
    EhRecognitionManifest result;

    SweepCounts counts;
    std::vector<SectionScan> sections;
    if (!decode_sections(image, &sections, &counts, error)) {
        return false;
    }
    result.executable_sections_scanned = counts.executable_sections_scanned;
    result.instructions_decoded = counts.instructions_decoded;
    result.decode_failures = counts.decode_failures;
    result.resync_bytes = counts.resync_bytes;

    // 01 import slots: map slot EA -> import slot for branch resolution and
    // collect the public EH-runtime-related names as read-out diagnostics.
    std::map<guest_ea, const loader::ImportSlot*> slot_map;
    for (const loader::ImportSlot& slot : image.imports) {
        slot_map.emplace(slot.slot_ea, &slot);
        const std::string& name = slot.key.name;
        const bool handler = !slot.key.by_ordinal && import_name_is_handler(name);
        const bool eh_name =
            handler || name == "RaiseException" || name == "RtlUnwind" ||
            name == "UnhandledExceptionFilter" ||
            name == "SetUnhandledExceptionFilter" ||
            name == "__CxxThrowException";
        if (eh_name) {
            EhImportFact fact;
            fact.slot_ea = slot.slot_ea;
            fact.dll_name = slot.dll_name;
            fact.symbol = slot.key.by_ordinal
                              ? std::string("#") +
                                    std::to_string(slot.key.ordinal)
                              : slot.key.name;
            fact.hint = slot.hint;
            fact.by_ordinal = slot.key.by_ordinal;
            fact.handler = handler;
            result.eh_imports.push_back(std::move(fact));
        }
        if (handler && !result.handler_import_symbol_present) {
            result.handler_import_symbol_present = true;
            result.handler_import_dll = slot.dll_name;
            result.handler_import_symbol = slot.key.name;
        }
    }
    result.import_slots_scanned = image.imports.size();
    std::sort(result.eh_imports.begin(), result.eh_imports.end(),
              [](const EhImportFact& a, const EhImportFact& b) {
                  return a.slot_ea < b.slot_ea;
              });

    // All fs:[0] accesses and all direct call targets are independent of the
    // candidate decisions. The accesses are retained even when no prologue
    // consumes them.
    std::vector<EhFs0Access> fs_accesses;
    std::set<guest_ea> direct_call_targets;
    for (const SectionScan& scan : sections) {
        for (const DecodedInsn& insn : scan.insns) {
            if (is_direct_call(insn) && insn.branch_target.has_value()) {
                direct_call_targets.insert(*insn.branch_target);
            }
            for (u8 i = 0; i < insn.operand_count; ++i) {
                EhFsAccessKind kind = EhFsAccessKind::Other;
                if (!fs0_access_at(insn, i, &kind)) {
                    continue;
                }
                EhFs0Access access;
                access.insn = make_evidence(
                    insn, image, scan.section, scan.section_index,
                    kind == EhFsAccessKind::Read
                        ? "fs0_read"
                        : (kind == EhFsAccessKind::Write ? "fs0_write"
                                                         : "fs0_other"));
                access.kind = kind;
                fs_accesses.push_back(std::move(access));
            }
        }
    }

    // Helper bodies are classified by their own decoded body, from the direct
    // call target. Only targets in executable sections are examined.
    std::map<guest_ea, HelperInfo> helper_info;
    std::set<guest_ea> fs_prologue_helpers;
    std::set<guest_ea> fs_epilogue_helpers;
    for (guest_ea target : direct_call_targets) {
        ++result.direct_call_targets_analyzed;
        HelperInfo info = analyze_helper(image, target);
        if (!info.executable) {
            continue;
        }
        if (info.returns && (info.has_fs0_read || info.has_fs0_write)) {
            ++result.fs_body_call_targets;
        }
        // A prologue helper has an fs read+write body and either passes the
        // handler in EAX (`push eax`, C++ EH family) or pushes a hard-coded
        // executable handler value (`push imm32`, SEH4 family). A body with
        // only an fs write and a ret is an epilogue helper. Plain EH functions
        // are call targets too, so the first-instruction shape is required.
        const bool cpp_prologue_helper =
            info.returns && info.has_fs0_read && info.has_fs0_write &&
            info.starts_with_push_eax;
        const bool seh4_prologue_helper =
            info.returns && info.has_fs0_read && info.has_fs0_write &&
            info.starts_with_push_imm32 &&
            classify_exec(image, info.first_push_imm32) == ExecClass::Ok;
        const bool epilogue_helper =
            info.returns && !info.has_fs0_read && info.has_fs0_write;
        if (cpp_prologue_helper || seh4_prologue_helper) {
            fs_prologue_helpers.insert(target);
        }
        if (epilogue_helper) {
            fs_epilogue_helpers.insert(target);
        }
        helper_info.emplace(target, std::move(info));
    }
    result.fs_prologue_helpers = fs_prologue_helpers.size();
    result.fs_epilogue_helpers = fs_epilogue_helpers.size();
    for (guest_ea target : direct_call_targets) {
        const auto it = helper_info.find(target);
        if (it == helper_info.end()) {
            continue;
        }
        if (fs_prologue_helpers.count(target) == 0 &&
            fs_epilogue_helpers.count(target) == 0) {
            continue;
        }
        EhHelperFact fact;
        fact.ea = target;
        EaLocation loc;
        if (locate_section(image, target, &loc) == EaSectionResult::Ok) {
            fact.rva = loc.rva;
            fact.section_index = loc.section_index;
            fact.section_name = loc.section->name;
        }
        fact.returns = it->second.returns;
        fact.has_fs0_read = it->second.has_fs0_read;
        fact.has_fs0_write = it->second.has_fs0_write;
        fact.starts_with_push_imm32 = it->second.starts_with_push_imm32;
        fact.starts_with_push_reg32 = it->second.starts_with_push_reg32;
        fact.starts_with_push_eax = it->second.starts_with_push_eax;
        fact.first_push_imm32 = it->second.first_push_imm32;
        fact.instructions_decoded = it->second.instructions_decoded;
        fact.evidence = it->second.evidence;
        sort_and_dedup_evidence(&fact.evidence);
        result.fs_helpers.push_back(std::move(fact));
    }

    std::map<guest_ea, EhCandidate> by_ea;

    for (const SectionScan& scan : sections) {
        const std::vector<DecodedInsn>& insns = scan.insns;
        const std::size_t n = insns.size();
        for (std::size_t i = 0; i < n; ++i) {
            const DecodedInsn& insn = insns[i];

            // --- Handler-stub shape: mov eax,<imm32>; jmp. ---
            u32 imm = 0;
            if (is_mov_eax_imm32(insn, &imm) && i + 1 < n) {
                const HandlerSecondInfo second = classify_handler_second(
                    image, slot_map, insns[i + 1]);
                if (second.signature) {
                    ++result.handler_stub_signature_sites;
                    EhCandidate candidate;
                    candidate.ea = insn.ea;
                    candidate.rva = static_cast<u32>(insn.ea - image.image_base);
                    candidate.section_index = scan.section_index;
                    candidate.section_name = scan.section->name;
                    candidate.kind = EhPatternKind::HandlerStub;
                    candidate.evidence.push_back(make_evidence(
                        insn, image, scan.section, scan.section_index,
                        "handler_stub_mov_eax_imm32"));
                    candidate.evidence.push_back(make_evidence(
                        insns[i + 1], image, scan.section, scan.section_index,
                        "handler_stub_jmp"));
                    candidate.has_funcinfo_ea = true;
                    candidate.funcinfo_ea = imm;
                    candidate.description =
                        "handler-stub shape: mov eax, imm32; jmp";

                    EhCandidateStatus status = EhCandidateStatus::PatternCandidate;
                    EhRejectionReason rejection = EhRejectionReason::None;
                    std::string reason;

                    // Target evidence first.
                    bool target_ok = false;
                    if (second.direct_jmp) {
                        candidate.has_transfer_target = true;
                        candidate.transfer_target_ea = second.direct_target;
                        const ExecClass cls =
                            classify_exec(image, second.direct_target);
                        if (cls == ExecClass::Ok) {
                            target_ok = true;
                            // A direct target may itself be a one-instruction
                            // import thunk; resolve it if the 01 import table
                            // names a CxxFrameHandler-family symbol.
                            const loader::ImportSlot* thunk_slot = nullptr;
                            if (resolve_handler_import_thunk(
                                    image, slot_map, second.direct_target,
                                    &thunk_slot)) {
                                set_import_fields(&candidate, thunk_slot);
                            }
                        } else {
                            target_ok = false;
                            rejection = exec_rejection(
                                cls, EhRejectionReason::JmpTargetOutsideImage,
                                EhRejectionReason::JmpTargetNotInSection,
                                EhRejectionReason::JmpTargetNotExecutable);
                            reason = rejection_reason_text(rejection, "");
                        }
                    } else if (second.import_jmp) {
                        target_ok = import_name_is_handler(
                            second.import_slot->key.name);
                        set_import_fields(&candidate, second.import_slot);
                        if (!target_ok) {
                            rejection = EhRejectionReason::ImportNotHandlerSymbol;
                            reason = rejection_reason_text(
                                rejection, second.import_slot->key.name);
                        }
                    }

                    // FuncInfo evidence.
                    EaLocation imm_loc;
                    const DataClass func_cls =
                        classify_data(image, imm, &imm_loc);
                    if (func_cls != DataClass::Ok) {
                        if (target_ok) {
                            status = EhCandidateStatus::Rejected;
                            rejection = func_cls == DataClass::OutsideImage
                                            ? EhRejectionReason::FuncInfoOutsideImage
                                            : EhRejectionReason::FuncInfoNotInRawBackedSection;
                            reason = rejection_reason_text(rejection, "");
                        }
                    } else {
                        u32 magic = 0;
                        if (!read_u32(image, imm, &magic)) {
                            if (target_ok) {
                                status = EhCandidateStatus::Rejected;
                                rejection = EhRejectionReason::FuncInfoNotInRawBackedSection;
                                reason = rejection_reason_text(rejection, "");
                            }
                        } else if (magic != kFuncInfoMagic) {
                            if (target_ok) {
                                status = EhCandidateStatus::Uncertain;
                                rejection = EhRejectionReason::FuncInfoMagicMissing;
                                reason = rejection_reason_text(rejection, "");
                            }
                        }
                    }

                    if (!target_ok) {
                        status = EhCandidateStatus::Rejected;
                    }
                    if (status == EhCandidateStatus::PatternCandidate &&
                        rejection != EhRejectionReason::None) {
                        rejection = EhRejectionReason::None;
                    }
                    candidate.status = status;
                    candidate.rejection = rejection;
                    candidate.reason = std::move(reason);

                    switch (status) {
                        case EhCandidateStatus::PatternCandidate:
                            ++result.handler_stub_candidates;
                            break;
                        case EhCandidateStatus::Uncertain:
                            ++result.handler_stub_uncertain;
                            break;
                        case EhCandidateStatus::Rejected:
                            ++result.handler_stub_rejected;
                            break;
                    }
                    merge_candidate(&by_ea, std::move(candidate));
                }
            }

            // --- C++ EH standard prologue: push -1; push handler; fs read;
            // ...; fs write. ---
            if (is_push_minus_one(insn) && i + 1 < n) {
                u32 handler_ea = 0;
                if (is_push_imm32_physical(insns[i + 1], &handler_ea)) {
                    std::size_t read_index = n;
                    for (std::size_t j = i + 2; j < n && j <= i + 5; ++j) {
                        if (is_fs0_read(insns[j])) {
                            read_index = j;
                            break;
                        }
                    }
                    if (read_index != n) {
                        const std::size_t write_index = find_fs0_write(
                            insns, read_index + 1, i + kPrologueWindow);
                        EhCandidate candidate;
                        candidate.ea = insn.ea;
                        candidate.rva =
                            static_cast<u32>(insn.ea - image.image_base);
                        candidate.section_index = scan.section_index;
                        candidate.section_name = scan.section->name;
                        candidate.kind = EhPatternKind::CppEhStandardPrologue;
                        candidate.evidence.push_back(make_evidence(
                            insn, image, scan.section, scan.section_index,
                            "push_minus_one"));
                        candidate.evidence.push_back(make_evidence(
                            insns[i + 1], image, scan.section,
                            scan.section_index, "push_handler"));
                        candidate.evidence.push_back(make_evidence(
                            insns[read_index], image, scan.section,
                            scan.section_index, "fs0_read"));
                        if (write_index != n) {
                            candidate.evidence.push_back(make_evidence(
                                insns[write_index], image, scan.section,
                                scan.section_index, "fs0_write"));
                        }
                        candidate.has_handler_ea = true;
                        candidate.handler_ea = handler_ea;
                        candidate.description =
                            "C++ EH standard prologue registration shape: "
                            "push -1; push handler; fs:[0] read; ...; fs:[0] "
                            "write";
                        EhRejectionReason rejection = EhRejectionReason::None;
                        if (!classify_handler_target(image, handler_ea,
                                                     &rejection)) {
                            candidate.status = EhCandidateStatus::Rejected;
                            candidate.rejection = rejection;
                            candidate.reason =
                                rejection_reason_text(rejection, "");
                            ++result.standard_prologue_rejected;
                        } else if (write_index == n) {
                            candidate.status = EhCandidateStatus::Uncertain;
                            candidate.rejection =
                                EhRejectionReason::MissingFs0Write;
                            candidate.reason =
                                rejection_reason_text(candidate.rejection, "");
                            ++result.standard_prologue_uncertain;
                        } else {
                            candidate.status =
                                EhCandidateStatus::PatternCandidate;
                            ++result.standard_prologue_candidates;
                        }
                        merge_candidate(&by_ea, std::move(candidate));
                    }
                }
            }

            // --- Inline SEH4 registration: push -2; push scope; push handler;
            // fs read; ...; fs write. ---
            if (is_push_minus_two(insn) && i + 2 < n) {
                u32 scope_ea = 0;
                u32 handler_ea = 0;
                if (is_push_imm32_physical(insns[i + 1], &scope_ea) &&
                    is_push_imm32_physical(insns[i + 2], &handler_ea)) {
                    std::size_t read_index = n;
                    for (std::size_t j = i + 3; j < n && j <= i + 6; ++j) {
                        if (is_fs0_read(insns[j])) {
                            read_index = j;
                            break;
                        }
                    }
                    if (read_index != n) {
                        const std::size_t write_index = find_fs0_write(
                            insns, read_index + 1, i + kPrologueWindow);
                        EhCandidate candidate;
                        candidate.ea = insn.ea;
                        candidate.rva =
                            static_cast<u32>(insn.ea - image.image_base);
                        candidate.section_index = scan.section_index;
                        candidate.section_name = scan.section->name;
                        candidate.kind = EhPatternKind::Seh4InlinePrologue;
                        candidate.evidence.push_back(make_evidence(
                            insn, image, scan.section, scan.section_index,
                            "inline_seh4_push_minus_two"));
                        candidate.evidence.push_back(make_evidence(
                            insns[i + 1], image, scan.section,
                            scan.section_index, "scope_table_push"));
                        candidate.evidence.push_back(make_evidence(
                            insns[i + 2], image, scan.section,
                            scan.section_index, "handler_push"));
                        candidate.evidence.push_back(make_evidence(
                            insns[read_index], image, scan.section,
                            scan.section_index, "fs0_read"));
                        if (write_index != n) {
                            candidate.evidence.push_back(make_evidence(
                                insns[write_index], image, scan.section,
                                scan.section_index, "fs0_write"));
                        }
                        candidate.has_scope_table_ea = true;
                        candidate.scope_table_ea = scope_ea;
                        candidate.has_handler_ea = true;
                        candidate.handler_ea = handler_ea;
                        candidate.description =
                            "SEH4 inline registration shape: push -2; push "
                            "scope; push handler; fs:[0] read; ...; fs:[0] "
                            "write";
                        EhRejectionReason rejection = EhRejectionReason::None;
                        if (!classify_scope_table(image, scope_ea,
                                                  &rejection)) {
                            candidate.status = EhCandidateStatus::Rejected;
                            candidate.rejection = rejection;
                            candidate.reason =
                                rejection_reason_text(rejection, "");
                        } else if (!classify_handler_target(image, handler_ea,
                                                            &rejection)) {
                            candidate.status = EhCandidateStatus::Rejected;
                            candidate.rejection = rejection;
                            candidate.reason =
                                rejection_reason_text(rejection, "");
                        } else if (write_index == n) {
                            candidate.status = EhCandidateStatus::Uncertain;
                            candidate.rejection =
                                EhRejectionReason::MissingFs0Write;
                            candidate.reason =
                                rejection_reason_text(candidate.rejection, "");
                        } else {
                            candidate.status =
                                EhCandidateStatus::PatternCandidate;
                            ++result.seh4_inline_candidates;
                        }
                        merge_candidate(&by_ea, std::move(candidate));
                    }
                }
            }
        }
    }

    // --- Helper-call shapes. These are scanned separately because they need
    // the helper-body classification above. ---
    for (const SectionScan& scan : sections) {
        const std::vector<DecodedInsn>& insns = scan.insns;
        const std::size_t n = insns.size();
        for (std::size_t i = 0; i < n; ++i) {
            // C++ EH prolog3: push <frame>; mov eax,<handler>; call <helper>.
            u32 frame_size = 0;
            u32 handler_ea = 0;
            if (is_push_imm32(insns[i], &frame_size) && i + 2 < n &&
                is_mov_eax_imm32(insns[i + 1], &handler_ea) &&
                is_direct_call(insns[i + 2]) &&
                insns[i + 2].branch_target.has_value()) {
                ++result.prolog3_shape_sites;
                const guest_ea helper = *insns[i + 2].branch_target;
                const auto helper_it = helper_info.find(helper);
                const bool is_cpp_helper =
                    helper_it != helper_info.end() &&
                    fs_prologue_helpers.count(helper) != 0 &&
                    helper_it->second.starts_with_push_eax;
                if (is_cpp_helper) {
                    EhCandidate candidate;
                    candidate.ea = insns[i].ea;
                    candidate.rva =
                        static_cast<u32>(insns[i].ea - image.image_base);
                    candidate.section_index = scan.section_index;
                    candidate.section_name = scan.section->name;
                    candidate.kind = EhPatternKind::CppEhPrologueHelperCall;
                    candidate.evidence.push_back(make_evidence(
                        insns[i], image, scan.section, scan.section_index,
                        "prologue_frame_size_push"));
                    candidate.evidence.push_back(make_evidence(
                        insns[i + 1], image, scan.section, scan.section_index,
                        "handler_address_mov_eax"));
                    candidate.evidence.push_back(make_evidence(
                        insns[i + 2], image, scan.section, scan.section_index,
                        "prologue_helper_call"));
                    for (const EhInstructionEvidence& ev :
                         helper_it->second.evidence) {
                        candidate.evidence.push_back(ev);
                    }
                    candidate.has_handler_ea = true;
                    candidate.handler_ea = handler_ea;
                    candidate.has_transfer_target = true;
                    candidate.transfer_target_ea = helper;
                    candidate.description =
                        "C++ EH prolog3-family call shape: push frame_size; "
                        "mov eax, handler; call fs-registration helper";
                    EhRejectionReason rejection = EhRejectionReason::None;
                    if (!classify_handler_target(image, handler_ea,
                                                 &rejection)) {
                        candidate.status = EhCandidateStatus::Rejected;
                        candidate.rejection = rejection;
                        candidate.reason =
                            rejection_reason_text(rejection, "");
                        ++result.prolog3_rejected;
                    } else {
                        candidate.status = EhCandidateStatus::PatternCandidate;
                        ++result.prolog3_helper_calls;
                    }
                    merge_candidate(&by_ea, std::move(candidate));
                } else if (helper_it != helper_info.end() &&
                           helper_it->second.executable) {
                    // A target in executable code whose body is not a
                    // push-register fs registration helper is a rejected shape.
                    EhCandidate candidate;
                    candidate.ea = insns[i].ea;
                    candidate.rva =
                        static_cast<u32>(insns[i].ea - image.image_base);
                    candidate.section_index = scan.section_index;
                    candidate.section_name = scan.section->name;
                    candidate.kind = EhPatternKind::CppEhPrologueHelperCall;
                    candidate.evidence.push_back(make_evidence(
                        insns[i], image, scan.section, scan.section_index,
                        "prologue_frame_size_push"));
                    candidate.evidence.push_back(make_evidence(
                        insns[i + 1], image, scan.section, scan.section_index,
                        "handler_address_mov_eax"));
                    candidate.evidence.push_back(make_evidence(
                        insns[i + 2], image, scan.section, scan.section_index,
                        "prologue_helper_call"));
                    candidate.has_handler_ea = true;
                    candidate.handler_ea = handler_ea;
                    candidate.has_transfer_target = true;
                    candidate.transfer_target_ea = helper;
                    candidate.status = EhCandidateStatus::Rejected;
                    candidate.rejection =
                        EhRejectionReason::HelperBodyNotFsPrologue;
                    candidate.reason =
                        rejection_reason_text(candidate.rejection, "");
                    candidate.description =
                        "helper-call shape rejected: call target body is not "
                        "an fs-registration helper with a register handler "
                        "push";
                    ++result.prolog3_rejected;
                    merge_candidate(&by_ea, std::move(candidate));
                }
            }

            // SEH4 prolog4: push <frame>; push <scope_table>; call <helper>.
            if (i + 2 < n && is_push_imm32(insns[i], &frame_size)) {
                u32 scope_ea = 0;
                if (is_push_imm32_physical(insns[i + 1], &scope_ea) &&
                    is_direct_call(insns[i + 2]) &&
                    insns[i + 2].branch_target.has_value()) {
                    ++result.seh4_prologue_shape_sites;
                    const guest_ea helper = *insns[i + 2].branch_target;
                    const auto helper_it = helper_info.find(helper);
                    const bool fs_prologue =
                        helper_it != helper_info.end() &&
                        fs_prologue_helpers.count(helper) != 0;
                    const bool is_seh4_helper =
                        fs_prologue &&
                        helper_it->second.starts_with_push_imm32 &&
                        classify_exec(image,
                                      helper_it->second.first_push_imm32) ==
                            ExecClass::Ok;
                    if (is_seh4_helper || fs_prologue) {
                        EhCandidate candidate;
                        candidate.ea = insns[i].ea;
                        candidate.rva =
                            static_cast<u32>(insns[i].ea - image.image_base);
                        candidate.section_index = scan.section_index;
                        candidate.section_name = scan.section->name;
                        candidate.kind = EhPatternKind::Seh4PrologueHelperCall;
                        candidate.evidence.push_back(make_evidence(
                            insns[i], image, scan.section, scan.section_index,
                            "prologue_frame_size_push"));
                        candidate.evidence.push_back(make_evidence(
                            insns[i + 1], image, scan.section,
                            scan.section_index, "scope_table_push"));
                        candidate.evidence.push_back(make_evidence(
                            insns[i + 2], image, scan.section,
                            scan.section_index, "prologue_helper_call"));
                        for (const EhInstructionEvidence& ev :
                             helper_it->second.evidence) {
                            candidate.evidence.push_back(ev);
                        }
                        candidate.has_scope_table_ea = true;
                        candidate.scope_table_ea = scope_ea;
                        candidate.has_handler_ea = true;
                        candidate.handler_ea =
                            helper_it->second.first_push_imm32;
                        candidate.has_transfer_target = true;
                        candidate.transfer_target_ea = helper;
                        candidate.description =
                            "SEH4 prolog4-family call shape: push "
                            "frame_size; push scope_table; call "
                            "fs-registration helper";
                        EhRejectionReason rejection =
                            EhRejectionReason::None;
                        if (!is_seh4_helper) {
                            candidate.status = EhCandidateStatus::Rejected;
                            candidate.rejection =
                                EhRejectionReason::HelperBodyNotFsPrologue;
                            candidate.reason = rejection_reason_text(
                                candidate.rejection,
                                "helper does not start with a push-imm "
                                "handler value");
                        } else if (!classify_scope_table(image, scope_ea,
                                                         &rejection)) {
                            candidate.status = EhCandidateStatus::Rejected;
                            candidate.rejection = rejection;
                            candidate.reason =
                                rejection_reason_text(rejection, "");
                        } else if (!classify_handler_target(
                                       image,
                                       helper_it->second.first_push_imm32,
                                       &rejection)) {
                            candidate.status = EhCandidateStatus::Rejected;
                            candidate.rejection = rejection;
                            candidate.reason =
                                rejection_reason_text(rejection, "");
                        } else {
                            candidate.status =
                                EhCandidateStatus::PatternCandidate;
                            ++result.seh4_prologue_candidates;
                        }
                        if (candidate.status ==
                            EhCandidateStatus::Rejected) {
                            ++result.seh4_prologue_rejected;
                        }
                        merge_candidate(&by_ea, std::move(candidate));
                    }
                }
            }

            // fs:[0]-restore helper calls. The helper family is unresolved.
            if (is_direct_call(insns[i]) &&
                insns[i].branch_target.has_value()) {
                const guest_ea helper = *insns[i].branch_target;
                if (fs_epilogue_helpers.count(helper) != 0) {
                    const auto helper_it = helper_info.find(helper);
                    EhCandidate candidate;
                    candidate.ea = insns[i].ea;
                    candidate.rva =
                        static_cast<u32>(insns[i].ea - image.image_base);
                    candidate.section_index = scan.section_index;
                    candidate.section_name = scan.section->name;
                    candidate.kind = EhPatternKind::EpilogueHelperCall;
                    candidate.evidence.push_back(make_evidence(
                        insns[i], image, scan.section, scan.section_index,
                        "epilogue_helper_call"));
                    if (helper_it != helper_info.end()) {
                        for (const EhInstructionEvidence& ev :
                             helper_it->second.evidence) {
                            candidate.evidence.push_back(ev);
                        }
                    }
                    candidate.has_transfer_target = true;
                    candidate.transfer_target_ea = helper;
                    candidate.status = EhCandidateStatus::Uncertain;
                    candidate.description =
                        "call to an fs:[0]-restore helper; C++ EH vs SEH4 "
                        "family not classified without 02 ownership";
                    ++result.epilogue_helper_calls;
                    merge_candidate(&by_ea, std::move(candidate));
                }
            }
        }
    }

    // Finalize candidates (ascending EA) and reference counts.
    result.candidates.reserve(by_ea.size());
    for (auto& entry : by_ea) {
        result.candidates.push_back(std::move(entry.second));
    }
    std::sort(result.candidates.begin(), result.candidates.end(),
              [](const EhCandidate& a, const EhCandidate& b) {
                  return a.ea < b.ea;
              });

    std::map<std::pair<EhPatternKind, guest_ea>, std::size_t> reference_counts;
    for (const EhCandidate& candidate : result.candidates) {
        if (candidate.status == EhCandidateStatus::PatternCandidate &&
            candidate.has_transfer_target) {
            ++reference_counts[
                {candidate.kind, candidate.transfer_target_ea}];
        }
    }
    for (EhCandidate& candidate : result.candidates) {
        if (candidate.has_transfer_target) {
            const auto it = reference_counts.find(
                {candidate.kind, candidate.transfer_target_ea});
            if (it != reference_counts.end()) {
                candidate.target_reference_count = it->second;
            }
        }
        if (candidate.kind == EhPatternKind::HandlerStub &&
            candidate.status == EhCandidateStatus::PatternCandidate &&
            candidate.has_transfer_target) {
            ++result.handler_stub_target_counts[
                candidate.transfer_target_ea];
        }
        if (candidate.target_reference_count > 1) {
            if (!candidate.description.empty()) {
                candidate.description += "; ";
            }
            candidate.description += "direct transfer target shared by " +
                                     std::to_string(
                                         candidate.target_reference_count) +
                                     " accepted " +
                                     eh_pattern_kind_name(candidate.kind) +
                                     " candidates";
        }
    }

    // Mark fs:[0] accesses that are direct evidence of a registration
    // candidate. Helper-body accesses stay unconsumed.
    for (const auto& candidate : result.candidates) {
        if (candidate.kind != EhPatternKind::CppEhStandardPrologue &&
            candidate.kind != EhPatternKind::Seh4InlinePrologue) {
            continue;
        }
        for (const EhInstructionEvidence& ev : candidate.evidence) {
            if (ev.role != "fs0_read" && ev.role != "fs0_write") {
                continue;
            }
            for (EhFs0Access& access : fs_accesses) {
                if (access.insn.ea != ev.ea || access.consumed) {
                    continue;
                }
                const bool want_write = ev.role == "fs0_write";
                if ((access.kind == EhFsAccessKind::Write) != want_write) {
                    continue;
                }
                access.consumed = true;
                access.consumed_by_ea = candidate.ea;
                break;
            }
        }
    }

    std::sort(fs_accesses.begin(), fs_accesses.end(),
              [](const EhFs0Access& a, const EhFs0Access& b) {
                  if (a.insn.ea != b.insn.ea) {
                      return a.insn.ea < b.insn.ea;
                  }
                  return a.kind < b.kind;
              });
    for (const EhFs0Access& access : fs_accesses) {
        if (access.kind == EhFsAccessKind::Read) {
            ++result.fs0_reads;
        } else if (access.kind == EhFsAccessKind::Write) {
            ++result.fs0_writes;
        } else {
            ++result.fs0_other;
        }
    }
    result.fs0_accesses = std::move(fs_accesses);

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::eh
