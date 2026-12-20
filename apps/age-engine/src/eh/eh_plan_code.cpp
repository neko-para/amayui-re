#include "eh/eh_plans.h"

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

constexpr std::size_t kPrologueScanLimit = 64;
constexpr std::size_t kHandlerScanLimit = 1024;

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

// Executable + raw-backed region starting at `address`, with the decode bytes
// clamped to min(vsize, raw_size) in the section and to the in-memory bytes
// (the same PE predicate as 03 function extent; 06 does not include it).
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

// Decode one instruction at `ea`. `limit_end != 0` clamps the bytes available
// to [ea, limit_end) so an instruction crossing the limit fails closed.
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
// Register write / operand helpers.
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
                *out = reg.index & 3u;  // AL..BL / AH..BH -> EAX..EBX
                return true;
            }
            break;
        default:
            break;
    }
    return false;
}

// Conservative "may write this GPR32" set. Caller-saved registers are cleared
// across Call; Unclassified clears everything; flags-only Cmp/Test write no
// register; Push/Pop/Leave write ESP (and Pop's register operand).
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
            mark(0);  // EAX
            mark(1);  // ECX
            mark(2);  // EDX
            return;
        case codegen::Op::Div:
        case codegen::Op::Idv:
        case codegen::Op::Mul:
            mark(0);  // EAX
            mark(2);  // EDX
            return;
        case codegen::Op::Stosd:
            mark(1);  // ECX
            mark(7);  // EDI
            return;
        case codegen::Op::Cdq:
            mark(2);  // EDX
            return;
        case codegen::Op::Push:
            mark(4);  // ESP
            return;
        case codegen::Op::Pop:
            mark(4);
            if (insn.operand_count >= 1) {
                mark_operand(insn.operands[0]);
            }
            return;
        case codegen::Op::Leave:
            mark(4);  // ESP
            mark(5);  // EBP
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
    // Mov/Movzx/Add/Inc/Sub/And/Or/Xor/Sar/Shr/Shl/Shld/Sbb/Neg/Lea: the
    // destination is operand[0] (a memory destination writes no register).
    if (insn.operand_count >= 1) {
        mark_operand(insn.operands[0]);
    }
}

bool writes_eax(const codegen::DecodedInsn& insn) {
    std::array<bool, 8> written{};
    mark_written_gpr32(insn, &written);
    return written[0];
}

// lea r32, [ebp + disp]  (src mem base EBP, no index, 32-bit address, Ss/None)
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

// mov fs:[0], r32
bool is_fs0_store(const codegen::DecodedInsn& insn, u8* src_gpr) {
    if (insn.op != codegen::Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    const codegen::Operand& src = insn.operands[1];
    if (dst.kind != codegen::OperandKind::Mem) {
        return false;
    }
    const codegen::MemOperand& mem = dst.mem;
    if (mem.segment != codegen::SegOverride::Fs) {
        return false;
    }
    if (mem.has_base || mem.has_index) {
        return false;
    }
    if (!mem.has_disp || mem.disp != 0) {
        return false;
    }
    if (mem.address_width_bits != 32) {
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

// mov eax, imm32 (same predicate as recognition's is_mov_eax_imm32).
bool is_mov_eax_imm32(const codegen::DecodedInsn& insn, u32* imm) {
    if (insn.op != codegen::Op::Mov || insn.operand_count != 2) {
        return false;
    }
    const codegen::Operand& dst = insn.operands[0];
    const codegen::Operand& src = insn.operands[1];
    if (dst.kind != codegen::OperandKind::Reg ||
        dst.reg.cls != codegen::RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(codegen::Gpr32::Eax) ||
        dst.width_bits != 32) {
        return false;
    }
    if (src.kind != codegen::OperandKind::Imm || src.imm_relative ||
        src.width_bits != 32 || src.imm_width_bits != 32) {
        return false;
    }
    if (imm != nullptr) {
        *imm = static_cast<u32>(src.imm);
    }
    return true;
}

// ---------------------------------------------------------------------------
// State slot (C++ EH standard prologue: node+8).
// ---------------------------------------------------------------------------

struct SlotFacts {
    bool analyzed = false;
    bool known = false;
    std::int32_t disp = 0;
    guest_ea lea_ea = 0;
    guest_ea fs_write_ea = 0;
};

void analyze_state_slot(const loader::PeImage& image,
                        const EhFunctionPlan& plan,
                        const EhRecognitionManifest* recognition,
                        SlotFacts* facts,
                        std::vector<std::string>* diagnostics) {
    *facts = SlotFacts{};
    const guest_ea anchor = plan.owner_candidate_anchor_ea;

    if (plan.registration_kind != EhPatternKind::CppEhStandardPrologue) {
        facts->analyzed = true;
        if (plan.registration_kind == EhPatternKind::CppEhPrologueHelperCall) {
            diagnostics->push_back(
                "state_slot_prologue_helper_call_unsupported: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor));
        } else {
            diagnostics->push_back(
                "state_slot_prologue_kind_unsupported: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " kind=" +
                std::string(eh_pattern_kind_name(plan.registration_kind)));
        }
        return;
    }
    if (recognition == nullptr) {
        facts->analyzed = false;
        diagnostics->push_back(
            "state_slot_recognition_missing: owner_candidate_anchor_ea=" +
            hex_ea(anchor));
        return;
    }

    // Match the same-anchor recognition candidate. Recognition merges kinds by
    // anchor, but hand-built manifests may contain several entries: require a
    // CppEhStandardPrologue PatternCandidate and ignore helper-body evidence
    // carried by other kinds.
    bool saw_any = false;
    bool saw_standard = false;
    std::vector<const EhCandidate*> accepted_standard;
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
            accepted_standard.push_back(&candidate);
        }
    }
    facts->analyzed = true;
    if (!saw_any) {
        diagnostics->push_back(
            "state_slot_recognition_candidate_missing: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor));
        return;
    }
    if (!saw_standard) {
        diagnostics->push_back(
            "state_slot_recognition_kind_mismatch: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor));
        return;
    }
    if (accepted_standard.empty()) {
        diagnostics->push_back(
            "state_slot_recognition_not_accepted: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor));
        return;
    }

    bool has_push_minus_one = false;
    bool have_fs_write = false;
    guest_ea fs_write_ea = 0;
    u8 fs_write_len = 0;
    bool fs_len_conflict = false;
    std::set<guest_ea> fs_write_eas;
    for (const EhCandidate* candidate : accepted_standard) {
        for (const EhInstructionEvidence& ev : candidate->evidence) {
            if (ev.role == "push_minus_one") {
                has_push_minus_one = true;
            } else if (ev.role == "fs0_write") {
                if (!have_fs_write) {
                    have_fs_write = true;
                    fs_write_ea = ev.ea;
                    fs_write_len = ev.length;
                } else if (ev.ea == fs_write_ea) {
                    if (ev.length != fs_write_len) {
                        fs_len_conflict = true;
                    }
                }
                fs_write_eas.insert(ev.ea);
            }
        }
    }
    if (!has_push_minus_one) {
        diagnostics->push_back(
            "state_slot_evidence_missing: owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " evidence=push_minus_one");
        return;
    }
    if (!have_fs_write || fs_write_eas.empty()) {
        diagnostics->push_back(
            "state_slot_evidence_missing: owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " evidence=fs0_write");
        return;
    }
    if (fs_write_eas.size() > 1 || fs_len_conflict) {
        diagnostics->push_back(
            "state_slot_evidence_multiple: owner_candidate_anchor_ea=" +
            hex_ea(anchor));
        return;
    }

    const guest_ea fs_write = fs_write_ea;
    if (fs_write <= anchor) {
        diagnostics->push_back(
            "state_slot_fs_write_before_anchor: owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " fs0_write_ea=" + hex_ea(fs_write));
        return;
    }

    std::array<bool, 8> pending{};
    std::array<std::int64_t, 8> pending_disp{};
    std::array<guest_ea, 8> pending_lea{};
    guest_ea cursor = anchor;
    std::size_t count = 0;
    while (cursor < fs_write) {
        if (count >= kPrologueScanLimit) {
            diagnostics->push_back(
                "state_slot_prologue_scan_limit: owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(cursor));
            return;
        }
        codegen::DecodedInsn insn;
        std::string detail;
        const DecodeStatus status = decode_at(image, cursor, 0, &insn, &detail);
        if (status != DecodeStatus::Ok) {
            diagnostics->push_back(
                "state_slot_prologue_decode_failed: owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(cursor) + " " + detail);
            return;
        }
        if (insn.flow == codegen::FlowClass::Jump ||
            insn.flow == codegen::FlowClass::Conditional ||
            insn.flow == codegen::FlowClass::Return ||
            insn.flow == codegen::FlowClass::Unsupported) {
            diagnostics->push_back(
                "state_slot_prologue_control_flow: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " ea=" + hex_ea(cursor));
            return;
        }
        if (static_cast<std::uint64_t>(cursor) + insn.length > fs_write) {
            diagnostics->push_back(
                "state_slot_fs_write_not_boundary: "
                "owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " fs0_write_ea=" + hex_ea(fs_write));
            return;
        }
        std::array<bool, 8> written{};
        mark_written_gpr32(insn, &written);
        for (std::size_t i = 0; i < written.size(); ++i) {
            if (written[i]) {
                pending[i] = false;
            }
        }
        u8 dst_gpr = 0;
        std::int64_t node_disp = 0;
        if (lea_node_disp(insn, &dst_gpr, &node_disp)) {
            pending[dst_gpr] = true;
            pending_disp[dst_gpr] = node_disp;
            pending_lea[dst_gpr] = cursor;
        }
        cursor += insn.length;
        ++count;
    }
    if (cursor != fs_write) {
        diagnostics->push_back(
            "state_slot_fs_write_not_boundary: owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " fs0_write_ea=" + hex_ea(fs_write));
        return;
    }

    // Decode the fs:[0] write itself.
    if (count >= kPrologueScanLimit) {
        diagnostics->push_back(
            "state_slot_prologue_scan_limit: owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " ea=" + hex_ea(fs_write));
        return;
    }
    codegen::DecodedInsn write_insn;
    std::string write_detail;
    const DecodeStatus write_status =
        decode_at(image, fs_write, 0, &write_insn, &write_detail);
    if (write_status != DecodeStatus::Ok) {
        diagnostics->push_back(
            "state_slot_fs_write_decode_failed: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " ea=" + hex_ea(fs_write) + " " + write_detail);
        return;
    }
    u8 src_gpr = 0;
    if (!is_fs0_store(write_insn, &src_gpr)) {
        diagnostics->push_back(
            "state_slot_fs_write_decoded_mismatch: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " ea=" + hex_ea(fs_write));
        return;
    }
    if (write_insn.length != fs_write_len) {
        diagnostics->push_back(
            "state_slot_fs_write_length_mismatch: "
            "owner_candidate_anchor_ea=" +
            hex_ea(anchor) + " ea=" + hex_ea(fs_write) + " decoded=" +
            std::to_string(write_insn.length) + " evidence=" +
            std::to_string(fs_write_len));
        return;
    }

    if (!pending[src_gpr]) {
        bool any_pending = false;
        for (bool p : pending) {
            if (p) {
                any_pending = true;
            }
        }
        if (any_pending) {
            diagnostics->push_back(
                "state_slot_reg_mismatch: owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " fs0_write_ea=" + hex_ea(fs_write) +
                " src_reg=" + std::to_string(src_gpr));
        } else {
            diagnostics->push_back(
                "state_slot_lea_missing: owner_candidate_anchor_ea=" +
                hex_ea(anchor) + " fs0_write_ea=" + hex_ea(fs_write));
        }
        return;
    }

    const std::int64_t node_disp = pending_disp[src_gpr];
    const std::int64_t state_disp = node_disp + 8;
    if (state_disp < std::numeric_limits<std::int32_t>::min() ||
        state_disp > std::numeric_limits<std::int32_t>::max()) {
        diagnostics->push_back("state_slot_overflow: owner_candidate_anchor_ea=" +
                               hex_ea(anchor));
        return;
    }
    facts->known = true;
    facts->disp = static_cast<std::int32_t>(state_disp);
    facts->lea_ea = pending_lea[src_gpr];
    facts->fs_write_ea = fs_write;
}

// ---------------------------------------------------------------------------
// State writes in explicit normal windows.
// ---------------------------------------------------------------------------

bool mem_matches_slot(const codegen::MemOperand& mem,
                      std::int32_t slot_disp) {
    return mem.has_base && mem.base.cls == codegen::RegClass::Gpr32 &&
           mem.base.index == static_cast<u8>(codegen::Gpr32::Ebp) &&
           !mem.has_index && mem.has_disp &&
           mem.disp == static_cast<std::int64_t>(slot_disp) &&
           mem.address_width_bits == 32 &&
           (mem.segment == codegen::SegOverride::Ss ||
            mem.segment == codegen::SegOverride::None);
}

bool operand_hits_slot(const codegen::Operand& op, std::int32_t slot_disp) {
    return op.kind == codegen::OperandKind::Mem &&
           mem_matches_slot(op.mem, slot_disp);
}

bool width_supported(u8 bits) {
    return bits == 8 || bits == 16 || bits == 32;
}

std::int32_t sign_extend_imm(u64 imm, u8 bits) {
    switch (bits) {
        case 8:
            return static_cast<std::int32_t>(
                static_cast<std::int8_t>(imm & 0xFFu));
        case 16:
            return static_cast<std::int32_t>(
                static_cast<std::int16_t>(imm & 0xFFFFu));
        case 32:
            return static_cast<std::int32_t>(static_cast<u32>(imm));
        default:
            return 0;
    }
}

void collect_writes(const codegen::DecodedInsn& insn,
                    std::int32_t slot_disp, std::vector<StateWrite>* writes,
                    std::vector<std::string>* diagnostics) {
    const auto& operands = insn.operands;
    const bool has_dst =
        insn.operand_count >= 1 && operands[0].kind == codegen::OperandKind::Mem &&
        operand_hits_slot(operands[0], slot_disp) &&
        width_supported(operands[0].width_bits);

    switch (insn.op) {
        case codegen::Op::Mov:
            if (has_dst) {
                StateWrite write;
                write.ea = insn.ea;
                write.width = static_cast<u8>(operands[0].width_bits / 8u);
                write.kind = StateWriteKind::Store;
                if (insn.operand_count >= 2 &&
                    operands[1].kind == codegen::OperandKind::Imm &&
                    !operands[1].imm_relative &&
                    operands[1].width_bits == operands[0].width_bits) {
                    write.value_known = true;
                    write.value =
                        sign_extend_imm(operands[1].imm, operands[0].width_bits);
                }
                writes->push_back(write);
            }
            return;
        case codegen::Op::Pop:
            if (has_dst) {
                StateWrite write;
                write.ea = insn.ea;
                write.width = static_cast<u8>(operands[0].width_bits / 8u);
                write.kind = StateWriteKind::Store;
                write.value_known = false;
                writes->push_back(write);
            }
            return;
        case codegen::Op::Add:
        case codegen::Op::Sub:
        case codegen::Op::And:
        case codegen::Op::Or:
        case codegen::Op::Xor:
        case codegen::Op::Inc:
        case codegen::Op::Neg:
        case codegen::Op::Sar:
        case codegen::Op::Shr:
        case codegen::Op::Shl:
        case codegen::Op::Shld:
        case codegen::Op::Sbb:
            if (has_dst) {
                StateWrite write;
                write.ea = insn.ea;
                write.width = static_cast<u8>(operands[0].width_bits / 8u);
                write.kind = StateWriteKind::ReadModifyWrite;
                write.value_known = false;
                writes->push_back(write);
            }
            return;
        case codegen::Op::Unclassified:
            for (u8 i = 0; i < insn.operand_count; ++i) {
                if (operand_hits_slot(operands[i], slot_disp)) {
                    diagnostics->push_back(
                        "state_write_op_unclassified_at_" + hex_ea(insn.ea));
                    break;
                }
            }
            return;
        default:
            return;
    }
}

bool validate_window(const loader::PeImage& image, const EhPlanCodeWindow& window,
                     std::string* error) {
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
            *error = "window " + hex_ea(window.begin) + ".." + hex_ea(window.end) +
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
    // Merged ranges must still be valid single-section ranges.
    for (const EhPlanCodeWindow& window : *merged) {
        if (!validate_window(image, window, error)) {
            return false;
        }
    }
    return true;
}

bool scan_windows(const loader::PeImage& image,
                  const std::vector<EhPlanCodeWindow>& merged,
                  const std::vector<EhPlanCodeWindow>& original,
                  bool have_slot, std::int32_t slot_disp,
                  std::vector<StateWrite>* writes,
                  std::vector<std::string>* diagnostics, std::string* error) {
    std::set<guest_ea> boundaries;
    for (const EhPlanCodeWindow& window : merged) {
        guest_ea cursor = window.begin;
        while (cursor < window.end) {
            boundaries.insert(cursor);
            codegen::DecodedInsn insn;
            std::string detail;
            const DecodeStatus status =
                decode_at(image, cursor, window.end, &insn, &detail);
            if (status != DecodeStatus::Ok) {
                if (error != nullptr) {
                    *error = "window " + hex_ea(window.begin) + ".." +
                             hex_ea(window.end) + " decode failed at " +
                             hex_ea(cursor) + ": " + detail;
                }
                return false;
            }
            if (static_cast<std::uint64_t>(cursor) + insn.length > window.end) {
                if (error != nullptr) {
                    *error = "window " + hex_ea(window.begin) + ".." +
                             hex_ea(window.end) + " instruction crosses end at " +
                             hex_ea(cursor);
                }
                return false;
            }
            if (have_slot) {
                collect_writes(insn, slot_disp, writes, diagnostics);
            }
            cursor += insn.length;
        }
        if (cursor != window.end) {
            if (error != nullptr) {
                *error = "window " + hex_ea(window.begin) + ".." +
                         hex_ea(window.end) + " did not end on a boundary";
            }
            return false;
        }
    }
    for (const EhPlanCodeWindow& window : original) {
        if (boundaries.find(window.begin) == boundaries.end()) {
            if (error != nullptr) {
                *error = "window begin " + hex_ea(window.begin) +
                         " is not an instruction boundary of the merged decode";
            }
            return false;
        }
    }
    std::sort(writes->begin(), writes->end(),
              [](const StateWrite& left, const StateWrite& right) {
                  return left.ea < right.ea;
              });
    writes->erase(std::unique(writes->begin(), writes->end(),
                              [](const StateWrite& left,
                                 const StateWrite& right) {
                                  return left.ea == right.ea;
                              }),
                  writes->end());
    return true;
}

// ---------------------------------------------------------------------------
// Handler exit (narrow, linear, continuation shape only).
// ---------------------------------------------------------------------------

void analyze_handler(const loader::PeImage& image, FuncletPlan* funclet,
                     std::vector<std::string>* diagnostics) {
    funclet->exit_kind = FuncletExit::Unknown;
    funclet->exit_analyzed = false;
    funclet->continuation_ea = 0;
    funclet->ret_ea = 0;
    if (funclet->kind != FuncletKind::Handler) {
        return;
    }
    funclet->exit_analyzed = true;
    const guest_ea start = funclet->ea;
    guest_ea cursor = start;
    std::size_t count = 0;
    bool candidate_valid = false;
    guest_ea candidate_imm = 0;

    while (true) {
        if (count >= kHandlerScanLimit) {
            diagnostics->push_back("handler_exit_scan_limit: ea=" +
                                   hex_ea(cursor));
            return;
        }
        codegen::DecodedInsn insn;
        std::string detail;
        const DecodeStatus status = decode_at(image, cursor, 0, &insn, &detail);
        if (status == DecodeStatus::NotExecutable) {
            diagnostics->push_back("handler_exit_not_executable: ea=" +
                                   hex_ea(cursor));
            return;
        }
        if (status != DecodeStatus::Ok) {
            diagnostics->push_back("handler_exit_decode_failed: ea=" +
                                   hex_ea(cursor) + " " + detail);
            return;
        }
        ++count;
        const guest_ea scanned_end = cursor + insn.length;
        switch (insn.flow) {
            case codegen::FlowClass::Return: {
                funclet->ret_ea = insn.ea;
                if (candidate_valid) {
                    funclet->exit_kind = FuncletExit::Continuation;
                    funclet->continuation_ea = candidate_imm;
                    if (!executable_region(image, candidate_imm).valid) {
                        diagnostics->push_back(
                            "handler_exit_continuation_not_executable: ea=" +
                            hex_ea(candidate_imm));
                    }
                    if (candidate_imm >= start && candidate_imm < scanned_end) {
                        diagnostics->push_back(
                            "handler_exit_continuation_inside_handler: ea=" +
                            hex_ea(candidate_imm));
                    }
                } else {
                    diagnostics->push_back("handler_exit_no_continuation: ea=" +
                                           hex_ea(insn.ea));
                }
                return;
            }
            case codegen::FlowClass::Jump:
            case codegen::FlowClass::Conditional:
            case codegen::FlowClass::Unsupported:
                diagnostics->push_back("handler_exit_unknown_shape: ea=" +
                                       hex_ea(insn.ea) + " op=" +
                                       std::string(insn.mnemonic));
                return;
            case codegen::FlowClass::Call:
                // Calls are allowed to continue, but clobber caller-saved
                // registers (EAX included), so the continuation candidate dies.
                candidate_valid = false;
                cursor += insn.length;
                continue;
            case codegen::FlowClass::None:
                break;
        }
        u32 imm = 0;
        if (is_mov_eax_imm32(insn, &imm)) {
            candidate_valid = true;
            candidate_imm = static_cast<guest_ea>(imm);
        } else if (writes_eax(insn)) {
            candidate_valid = false;
        }
        cursor += insn.length;
    }
}

}  // namespace

bool apply_eh_plan_code_facts(const loader::PeImage& image,
                              const EhPlanCodeInputs& inputs,
                              EhPlanManifest* plans, std::string* error) {
    if (plans == nullptr) {
        if (error != nullptr) {
            *error = "plans is null";
        }
        return false;
    }

    // Owner anchor -> plan indices. Anchors from the metadata builder are
    // unique; an ambiguous anchor is a configuration error, not something to
    // silently split.
    std::map<guest_ea, std::vector<std::size_t>> plans_by_anchor;
    for (std::size_t i = 0; i < plans->functions.size(); ++i) {
        plans_by_anchor[plans->functions[i].owner_candidate_anchor_ea].push_back(
            i);
    }
    auto lookup_unique_plan = [&plans_by_anchor](guest_ea anchor,
                                                 std::string* detail) {
        const auto it = plans_by_anchor.find(anchor);
        if (it == plans_by_anchor.end() || it->second.empty()) {
            if (detail != nullptr) {
                *detail = "owner_candidate_anchor_ea " + hex_ea(anchor) +
                          " is not present in plans->functions";
            }
            return false;
        }
        if (it->second.size() != 1) {
            if (detail != nullptr) {
                *detail = "owner_candidate_anchor_ea " + hex_ea(anchor) +
                          " matches multiple plans";
            }
            return false;
        }
        return true;
    };

    std::map<guest_ea, const EhOwnerCodeInput*> owner_inputs;
    for (const EhOwnerCodeInput& input : inputs.owners) {
        if (owner_inputs.find(input.owner_candidate_anchor_ea) !=
            owner_inputs.end()) {
            if (error != nullptr) {
                *error = "duplicate owner code input for "
                         "owner_candidate_anchor_ea " +
                         hex_ea(input.owner_candidate_anchor_ea);
            }
            return false;
        }
        std::string detail;
        if (!lookup_unique_plan(input.owner_candidate_anchor_ea, &detail)) {
            if (error != nullptr) {
                *error = detail;
            }
            return false;
        }
        owner_inputs.emplace(input.owner_candidate_anchor_ea, &input);
    }

    std::map<guest_ea, const EhStateInput*> state_inputs;
    std::map<guest_ea, std::vector<StateObservation>> normalized_observations;
    for (const EhStateInput& input : inputs.state_inputs) {
        if (state_inputs.find(input.owner_candidate_anchor_ea) !=
            state_inputs.end()) {
            if (error != nullptr) {
                *error = "duplicate state input for "
                         "owner_candidate_anchor_ea " +
                         hex_ea(input.owner_candidate_anchor_ea);
            }
            return false;
        }
        std::string detail;
        if (!lookup_unique_plan(input.owner_candidate_anchor_ea, &detail)) {
            if (error != nullptr) {
                *error = detail;
            }
            return false;
        }
        state_inputs.emplace(input.owner_candidate_anchor_ea, &input);

        std::map<guest_ea, StateObservation> by_site;
        std::vector<StateObservation> observations;
        for (const StateObservation& raw : input.observations) {
            StateObservation observation = raw;
            // CallerInput is the only source in this slice.
            observation.source = StateObservationSource::CallerInput;
            const auto it = by_site.find(observation.site_ea);
            if (it != by_site.end()) {
                if (it->second.known != observation.known ||
                    it->second.state != observation.state) {
                    if (error != nullptr) {
                        *error = "conflicting state observations for site " +
                                 hex_ea(observation.site_ea) + " owner " +
                                 hex_ea(input.owner_candidate_anchor_ea);
                    }
                    return false;
                }
                continue;
            }
            by_site.emplace(observation.site_ea, observation);
            observations.push_back(observation);
        }
        std::sort(observations.begin(), observations.end(),
                  [](const StateObservation& left,
                     const StateObservation& right) {
                      if (left.site_ea != right.site_ea) {
                          return left.site_ea < right.site_ea;
                      }
                      if (left.known != right.known) {
                          return left.known < right.known;
                      }
                      return left.state < right.state;
                  });
        normalized_observations.emplace(
            input.owner_candidate_anchor_ea, std::move(observations));
    }

    // Work on a copy so any hard failure leaves *plans completely untouched.
    EhPlanManifest work = *plans;

    for (EhFunctionPlan& plan : work.functions) {
        // Whole recompute of the 06-M1c-2 fields.
        plan.state_slot_analyzed = false;
        plan.state_slot_known = false;
        plan.state_slot_ebp_disp = 0;
        plan.state_slot_lea_ea = 0;
        plan.state_slot_fs_write_ea = 0;
        plan.state_writes_analyzed = false;
        plan.state_writes.clear();
        plan.state_observations.clear();
        plan.code_diagnostics.clear();
        for (FuncletPlan& funclet : plan.funclets) {
            funclet.exit_kind = FuncletExit::Unknown;
            funclet.exit_analyzed = false;
            funclet.continuation_ea = 0;
            funclet.ret_ea = 0;
        }

        SlotFacts slot;
        analyze_state_slot(image, plan, inputs.recognition, &slot,
                           &plan.code_diagnostics);
        plan.state_slot_analyzed = slot.analyzed;
        plan.state_slot_known = slot.known;
        plan.state_slot_ebp_disp = slot.disp;
        plan.state_slot_lea_ea = slot.lea_ea;
        plan.state_slot_fs_write_ea = slot.fs_write_ea;

        for (FuncletPlan& funclet : plan.funclets) {
            analyze_handler(image, &funclet, &plan.code_diagnostics);
        }

        const guest_ea anchor = plan.owner_candidate_anchor_ea;
        const auto obs_it = normalized_observations.find(anchor);
        if (obs_it != normalized_observations.end()) {
            plan.state_observations = obs_it->second;
        }

        const auto owner_it = owner_inputs.find(anchor);
        if (owner_it == owner_inputs.end()) {
            if (slot.known) {
                plan.code_diagnostics.push_back(
                    "state_write_windows_missing: owner_candidate_anchor_ea=" +
                    hex_ea(anchor));
            }
        } else {
            std::vector<EhPlanCodeWindow> original;
            std::vector<EhPlanCodeWindow> merged;
            std::string window_error;
            if (!normalize_windows(image, owner_it->second->normal_windows,
                                   &original, &merged, &window_error)) {
                if (error != nullptr) {
                    *error = "owner " + hex_ea(anchor) + ": " + window_error;
                }
                return false;
            }
            if (merged.empty()) {
                if (slot.known) {
                    plan.code_diagnostics.push_back(
                        "state_write_windows_missing: "
                        "owner_candidate_anchor_ea=" +
                        hex_ea(anchor));
                }
            } else {
                std::vector<StateWrite> writes;
                std::string scan_error;
                if (!scan_windows(image, merged, original, slot.known, slot.disp,
                                  &writes, &plan.code_diagnostics,
                                  &scan_error)) {
                    if (error != nullptr) {
                        *error =
                            "owner " + hex_ea(anchor) + ": " + scan_error;
                    }
                    return false;
                }
                if (slot.known) {
                    plan.state_writes = std::move(writes);
                    plan.state_writes_analyzed = true;
                } else {
                    plan.code_diagnostics.push_back(
                        "state_write_scan_slot_unknown: "
                        "owner_candidate_anchor_ea=" +
                        hex_ea(anchor));
                }
            }
        }
        finish_diagnostics(&plan.code_diagnostics);
    }

    *plans = std::move(work);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

}  // namespace age::engine::eh
