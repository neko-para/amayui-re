// Module 03 R2 S2a: unified validated-instruction facts (`InsnEffects`).
//
// `InsnEffects` is the single verified instruction payload produced by the
// union classifier (shared table union EH-frame facts table) and stored once in
// `CfgInsn.effects`. It is a fact record for the analyzer/dataflow/structure
// pass, NOT an output IR or a second semantic layer: consumers never
// re-decode or re-parse an instruction.
//
// This header deliberately does not include validator.h / cfg.h /
// analysis_projection.h (no include cycles). `ValidatedInsn` (the public
// compatibility wrapper with the decoded instruction attached) stays in
// validator.h.
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "analysis/abi_facts.h"
#include "analysis/ir.h"

namespace age::engine::codegen {

// One register effect of an instruction. Gpr8 operands map to their parent
// 32-bit GPR with a byte offset (0 = low 8 bits, 1 = high 8 bits) so the
// analysis can track byte-granular definedness and parent-preserving writes.
struct ValidatedRegEffect {
    Gpr32 gpr = Gpr32::Eax;
    u8 width_bits = 32;
    u8 byte_offset = 0;
    bool read = false;
    bool write = false;
};

enum class ValidatedMemKind : u8 {
    StackArg,
    StackLocal,
    General,
    // EBP-relative memory with an index/scale: never a fixed local slot.
    FrameIndexed,
    // EBP-relative memory without an index that is neither a negative local
    // nor an ABI stack argument (e.g. [ebp+4], non-aligned positive disp,
    // 8-bit positive disp). Recorded as a frame access, never silently dropped.
    FrameOther,
    // Absolute memory (`[disp32]`, no base/index).
    Absolute,
};

struct ValidatedMemAccess {
    ValidatedMemKind kind = ValidatedMemKind::General;
    u8 width_bits = 0;
    bool has_base = false;
    Gpr32 base = Gpr32::Eax;
    bool has_index = false;
    Gpr32 index = Gpr32::Eax;
    u8 scale = 1;
    std::int32_t disp = 0;
    bool write = false;
    // R2 S2a: a memory operand can be read and/or written (RMW sets both).
    bool read = false;
    // Effective segment override carried from the decoded instruction (Fs is
    // only valid for the fs:[0] EH-node move forms).
    SegOverride segment = SegOverride::None;
    // LEA forms the address without reading memory; an indirect call target
    // memory operand is addressed but not part of memory_reads/memory_writes.
    bool is_lea_address = false;
    bool is_call_target = false;
};

// Unified instruction form/effect tags. The structure pass rewrites
// role/structure to the authoritative function roles; the classifier only
// fills form defaults.
struct InsnEffects {
    InsnRole role = InsnRole::Abort;
    StructuralKind structure = StructuralKind::None;
    FlagsFacts flags;
    std::vector<ValidatedRegEffect> regs;
    std::optional<ValidatedMemAccess> mem;

    // Push/pop shape.
    bool is_push = false;
    bool push_imm = false;
    bool push_reg = false;
    bool push_ebp = false;
    u32 push_imm_value = 0;
    Gpr32 push_reg_index = Gpr32::Eax;
    bool is_pop = false;
    Gpr32 pop_reg_index = Gpr32::Eax;

    // Call shape (all target kinds).
    bool is_call = false;
    CallTargetKind call_kind = CallTargetKind::Direct;
    guest_ea call_target_ea = 0;
    Gpr32 call_target_reg = Gpr32::Eax;
    std::optional<ValidatedMemAccess> call_target_mem;

    // LEA / fs:[0] / frame structural shape.
    bool is_lea = false;
    // `jmp reg`: accepted as an indirect tail return for analysis/ABI; the
    // Action lowering for this dynamic tail call is not implemented.
    bool is_indirect_tail_jmp = false;
    // `lea esp,[esp+0]` is a no-effect stack hint (observed at function entry).
    bool is_lea_esp_noop = false;
    // Function-entry MSVC hotpatch nop (`mov edi,edi`, 2 bytes, no prefixes)
    // classified at the function entry EA only; its EDI read/write effects are
    // cleared and the structure pass requires the standard EBP prologue.
    bool is_hotpatch_nop = false;
    Gpr32 lea_dst = Gpr32::Eax;
    bool is_fs0 = false;
    bool fs0_read = false;
    bool fs0_write = false;
    Gpr32 fs0_reg = Gpr32::Eax;
    bool is_mov_ebp_esp = false;
    bool is_mov_esp_ebp = false;
    bool is_sub_esp_imm = false;
    bool is_add_esp_imm = false;
    bool is_mov_mem_ebp_esp = false;
    bool is_xor_ebp = false;
    Gpr32 xor_ebp_reg = Gpr32::Eax;
    // `mov r32,esp` (non-frame destination): a union-only value form that the
    // generator's emitter-support predicate rejects.
    bool is_mov_reg_esp = false;
    // The only accepted 16-bit form: test r16,r16.
    bool is_16bit_test = false;
};

}  // namespace age::engine::codegen
