// Shared switch jump-table facts (no PE dependency).
//
// Produced by the extent recovery layer after it proves a complete, fail-closed
// jump-table dispatch site from PE bytes. Consumed by the body ABI scanner and
// the C++ emitter without exposing loader/PE types to those layers.
#pragma once

#include <vector>

#include "age/contracts/types.h"

namespace age::engine::codegen {

enum class SwitchShape : u8 {
    // cmp r32, imm; ja default; ...; jmp ds:[table + r32*4]
    DirectDword = 0,
    // cmp r_old, imm; ja default; ...; movzx r_new, byte ptr
    // [byte_table + r_old]; ...; jmp ds:[dword_table + r_new*4]
    ByteMappedDword,
};

// One case label of the emitted C++ switch. `index` is the dword-table index
// value tested by the indirect jump's index register:
//   - DirectDword: original switch index (0..imm).
//   - ByteMappedDword: the mapped byte value v read from byte_table, indexing
//     dword_table + 4*v. Only referenced byte values have a case row.
struct SwitchCaseFact {
    u32 index = 0;
    guest_ea target_ea = 0;
};

struct SwitchTableFact {
    guest_ea site_ea = 0;        // indirect-memory jmp instruction EA
    guest_ea default_ea = 0;     // `ja default` target EA
    guest_ea table_ea = 0;       // dword jump table base EA
    guest_ea byte_table_ea = 0;  // byte table base EA (ByteMappedDword only)
    // Gpr32 index of the indirect jump memory operand (r_new for byte-mapped,
    // which equals r_old in the in-place form).
    u8 index_reg = 0;
    SwitchShape shape = SwitchShape::DirectDword;
    std::vector<SwitchCaseFact> cases;  // sorted by index, unique indices
};

}  // namespace age::engine::codegen
