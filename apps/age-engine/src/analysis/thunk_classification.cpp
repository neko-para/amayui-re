// Module 02 S8 (minimal slice): import-thunk classification.
// See thunk_classification.h for the strict mechanical predicate and the
// explicit non-goals (no IAT value read, no DLL tracking, no ABI inference).
#include "analysis/thunk_classification.h"

#include <algorithm>
#include <span>
#include <string>

#include "analysis/decode.h"
#include "analysis/ir.h"

namespace age::engine::analysis {
namespace {

constexpr u8 kImportJmpLength = 6;
constexpr u8 kIndirectJmpMemoryOpcode0 = 0xFF;
constexpr u8 kIndirectJmpMemoryOpcode1 = 0x25;

bool fail(ThunkClassification* out, std::string why) {
    out->kind = ThunkKind::None;
    out->detail = std::move(why);
    return false;
}

// Executable + raw-backed region starting at `address`, with the available
// bytes clamped to min(vsize, raw_size) within one section and to the loaded
// PE bytes. Same visibility rule as function_extent recovery. Never crosses a
// section boundary.
bool executable_raw_region(const loader::PeImage& image, guest_ea address,
                           std::size_t* offset, std::size_t* available) {
    if (address < image.image_base) {
        return false;
    }
    const u64 rva64 = static_cast<u64>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) {
        return false;
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    const u64 delta = rva64 - section->va;
    if (delta >= section->raw_size) {
        return false;
    }
    const u64 span = std::min<u64>(section->vsize, section->raw_size);
    if (delta >= span) {
        return false;
    }
    const u64 file_offset = static_cast<u64>(section->raw_offset) + delta;
    if (file_offset >= image.bytes.size()) {
        return false;
    }
    u64 count = span - delta;
    count = std::min<u64>(count, image.bytes.size() - file_offset);
    if (count == 0) {
        return false;
    }
    *offset = static_cast<std::size_t>(file_offset);
    *available = static_cast<std::size_t>(count);
    return true;
}

u32 read_le32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

}  // namespace

ThunkClassification classify_import_thunk(const loader::PeImage& image,
                                          guest_ea entry_ea) {
    ThunkClassification result;

    if (entry_ea == 0) {
        fail(&result, "entry_ea is 0");
        return result;
    }

    std::size_t offset = 0;
    std::size_t available = 0;
    if (!executable_raw_region(image, entry_ea, &offset, &available)) {
        fail(&result, "entry is not in an executable raw-backed PE section");
        return result;
    }
    if (available < kImportJmpLength) {
        fail(&result, "entry has fewer than 6 raw-backed bytes");
        return result;
    }

    std::array<u8, kImportJmpLength> raw{};
    for (std::size_t i = 0; i < raw.size(); ++i) {
        raw[i] = image.bytes[offset + i];
    }

    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(raw.data(), raw.size()), entry_ea);
    if (!decoded.ok()) {
        std::string why = "entry instruction did not decode";
        if (decoded.error.has_value() && !decoded.error->reason.empty()) {
            why += ": " + decoded.error->reason;
        }
        fail(&result, std::move(why));
        return result;
    }
    const codegen::DecodedInsn& insn = *decoded.insn;

    if (insn.length != kImportJmpLength) {
        fail(&result, "entry instruction is not 6 bytes");
        return result;
    }
    if (insn.op != codegen::Op::Jmp ||
        insn.branch != codegen::BranchKind::IndirectMem) {
        fail(&result, "entry instruction is not Op::Jmp / BranchKind::IndirectMem");
        return result;
    }
    if (insn.operand_count != 1 ||
        insn.operands[0].kind != codegen::OperandKind::Mem) {
        fail(&result, "entry instruction does not have a single memory operand");
        return result;
    }
    const codegen::MemOperand& mem = insn.operands[0].mem;
    if (mem.has_base || mem.has_index) {
        fail(&result, "memory operand has a base or index register");
        return result;
    }
    if (mem.address_width_bits != 32 || insn.address_width_bits != 32) {
        fail(&result, "memory operand is not a 32-bit absolute address");
        return result;
    }
    if (insn.operands[0].width_bits != 32) {
        fail(&result, "memory operand is not a 32-bit dword");
        return result;
    }
    if (insn.legacy_prefix_count != 0 ||
        insn.seg_override != codegen::SegOverride::None ||
        insn.operand_size_override || insn.address_size_override ||
        insn.rep != 0 || insn.lock || insn.has_other_prefix ||
        insn.encoding != codegen::InstructionEncoding::Legacy) {
        fail(&result, "entry instruction carries a prefix or non-legacy encoding");
        return result;
    }
    if (raw[0] != kIndirectJmpMemoryOpcode0 ||
        raw[1] != kIndirectJmpMemoryOpcode1) {
        fail(&result, "entry bytes are not FF 25 <disp32>");
        return result;
    }

    const u32 disp = read_le32(raw.data() + 2);
    // The decoder's displacement must agree with the raw disp32 bytes.
    const u32 decoded_disp = static_cast<u32>(mem.disp);
    if (decoded_disp != disp) {
        fail(&result, "decoded displacement does not match the raw disp32");
        return result;
    }

    const loader::ImportSlot* matched = nullptr;
    for (const loader::ImportSlot& slot : image.imports) {
        if (slot.slot_ea != disp) {
            continue;
        }
        if (matched != nullptr) {
            fail(&result, "disp32 matches more than one PE import slot");
            return result;
        }
        matched = &slot;
    }
    if (matched == nullptr) {
        fail(&result, "disp32 is not a PE import slot EA");
        return result;
    }
    if (disp < image.image_base ||
        static_cast<u64>(image.image_base) + matched->slot_rva !=
            static_cast<u64>(matched->slot_ea) ||
        disp - image.image_base != matched->slot_rva) {
        fail(&result, "import slot EA/RVA does not match the image base");
        return result;
    }

    result.kind = ThunkKind::ImportJmpIat;
    result.import.entry_ea = entry_ea;
    result.import.jmp_ea = entry_ea;
    result.import.iat_slot_ea = matched->slot_ea;
    result.import.iat_slot_rva = matched->slot_rva;
    result.import.dll_name = matched->dll_name;
    result.import.key = matched->key;
    result.import.hint = matched->hint;
    result.import.length = kImportJmpLength;
    result.import.bytes = raw;
    result.detail.clear();
    return result;
}

}  // namespace age::engine::analysis
