#pragma once

// Module 02 S8 (minimal slice): import-thunk classification.
//
// This is a structural classification only. It answers: "is this entry
// exactly a `jmp dword ptr [<PE import slot>]`?" and, if so, which parsed PE
// import slot it targets. It never reads the IAT slot value, never follows the
// import to a DLL, never infers an ABI/signature from a DLL/function name or
// ordinal, and never resolves a vtable/object target.
//
// The predicate is mechanical and strict:
//   1. the entry EA lies in an executable, raw-backed PE section;
//   2. the raw bytes at the entry are exactly `FF 25 <disp32>` (6 bytes), and
//      the decoder yields one `Op::Jmp` / `BranchKind::IndirectMem` instruction
//      of length 6 with a single 32-bit absolute memory operand (no base/index,
//      no prefix of any kind);
//   3. `<disp32>` equals one `PeImage::imports[].slot_ea`.
//
// The classifier does not modify or relax the unified analyzer's rejection of
// indirect-memory jmp forms; callers classify before extent/analysis and keep
// the entry as a closure member with an explicit "no body ABI" result.

#include <array>
#include <string>

#include "age/contracts/types.h"
#include "loader/pe_image.h"

namespace age::engine::analysis {

enum class ThunkKind : u8 {
    None = 0,
    ImportJmpIat = 1,  // entry is exactly `jmp dword ptr [<PE import slot>]`
};

struct ImportThunkFact {
    guest_ea entry_ea = 0;
    guest_ea jmp_ea = 0;          // == entry_ea for this form
    guest_ea iat_slot_ea = 0;     // abs32 operand, equal to imports[].slot_ea
    u32 iat_slot_rva = 0;         // == iat_slot_ea - image.image_base
    std::string dll_name;
    loader::ImportKey key;        // imported function name or ordinal
    u16 hint = 0;
    u8 length = 0;                // 6
    std::array<u8, 6> bytes{};    // FF 25 <disp32>
};

struct ThunkClassification {
    ThunkKind kind = ThunkKind::None;
    ImportThunkFact import;
    std::string detail;  // non-classification reason (diagnostics only)
};

// Pure, read-only. ImportJmpIat iff entry_ea is in an executable raw-backed
// section, decodes as exactly `FF 25 <disp32>` (6 bytes), and disp32 is an
// imports[].slot_ea. It does not resolve a code target, read the IAT value, or
// infer an ABI.
ThunkClassification classify_import_thunk(const loader::PeImage& image,
                                          guest_ea entry_ea);

}  // namespace age::engine::analysis
