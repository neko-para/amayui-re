// Module 03 slice S1b: minimal V1 straight-line leaf AbiFacts (machine facts).
//
// This is an analysis library only. It does not infer an ABI, build a
// GuestAbi, discover functions/extents, build a CFG/SSA, analyze flags, or
// emit code. It records the small, explicit machine-fact subset that module 02
// can consume for a straight-line V1 leaf.
//
// IMPORTANT: this is NOT a complete S1 AbiFacts. Only the fields declared
// below are analyzed. Design 03/02 fields that are deliberately NOT present
// (and must not be treated as "none"/empty facts) include:
//   saved_restored, call_sites, tail_targets, byval_copy_shape,
//   frame_local_aliases, eh_region, flags_cross_call, address_taken,
//   function_pointer_uses; NormalReturn's return-output location and
//   definition-source fields (and per-return definition-source facts); and
//   every stack-base model other than NoStackAccess/Unknown.
// The analyzer rejects all forms that would require those facts (calls,
// branches/tail jumps, memory operands, EH/trap/FP/SSE/MMX, etc.). Consumers
// must treat absent facts as unanalyzed/unknown, never as evidence of absence.
// In particular, exit_writes is not a substitute for the full per-return
// return-output/definition-source facts of a complete S1 AbiFacts.
#pragma once

#include <span>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"

namespace age::engine::codegen {

// The analyzed scope is explicit so a consumer cannot mistake this subset for
// the complete S1 AbiFacts. A default-constructed AbiFacts is Unanalyzed; only
// a successful analyze_leaf_facts call sets V1StraightLineLeaf.
enum class AbiFactsScope : u8 {
    Unanalyzed = 0,
    V1StraightLineLeaf,
};

// V1 only needs these two states. EBP/ESP/FPO/fuzzy-sp/EH-prologue frame
// models are intentionally not invented here.
enum class StackBaseModel : u8 {
    // Only a pure value/nop + ret leaf (no structural frame form) gets this.
    // The analyzer rejects every explicit memory operand, so no stack/local
    // memory access is present. Ret alone is not a structural frame form.
    NoStackAccess = 0,
    // Any structural frame form was seen in this slice (push/pop ebp,
    // mov ebp,esp, mov esp,ebp, sub esp,imm, leave). This slice performs no 03
    // frame analysis and has no 05 FramePlan, so the frame model is unknown
    // (frame_unknown=true); it is not a claim of "no stack access".
    Unknown,
};

// One normal return site. This V1 slice only accepts a final near ret/ret
// imm16, so tail_jump is always false when facts exist.
struct NormalReturn {
    guest_ea ea = 0;
    u16 ret_imm_bytes = 0;
    bool tail_jump = false;

    friend bool operator==(const NormalReturn&, const NormalReturn&) = default;
};

// Structure kept for the V1 AbiFacts shape; this slice always leaves
// stack_arg_reads empty because memory/stack reads are rejected.
struct StackArgRead {
    guest_ea address = 0;
    u8 width_bits = 0;
    bool written_before_read = false;
    bool byval_copy = false;
    bool object_field = false;

    friend bool operator==(const StackArgRead&, const StackArgRead&) = default;
};

struct AbiFacts {
    AbiFactsScope scope = AbiFactsScope::Unanalyzed;

    // GPRs read before any write on the straight-line path. EBP/ESP
    // structural uses are excluded. Uses module 02's Reg/RegSet vocabulary.
    abi::RegSet entry_live_in;

    // GPRs written on the path to ret (the defined-at-ret set). Records every
    // non-ESP/EBP GPR the function writes (EBX/ESI/EDI included); it is not
    // limited to the codegen leaf's EAX/ECX/EDX restriction. EBP/ESP
    // structural uses are excluded.
    abi::RegSet exit_writes;

    // Exactly one final near ret/ret imm16 in this slice.
    std::vector<NormalReturn> normal_returns;

    // NoStackAccess only for a pure value/nop + ret leaf; Unknown when any
    // structural frame form was present (this slice does not analyze frames).
    StackBaseModel stack_base_model = StackBaseModel::Unknown;
    // True when any structural frame form was present (frame model not
    // analyzed); false only for a pure value/nop + ret leaf.
    bool frame_unknown = true;

    // Always empty in this slice; the structure is retained for 02.
    std::vector<StackArgRead> stack_arg_reads;
    // Always empty in this slice.
    std::vector<guest_ea> arg_address_taken;
};

// Analyze the raw guest bytes of one V1 straight-line leaf function.
//
// Requirements:
//   - function_ea != 0 (0 is the reserved null guest_fn32; the caller supplies
//     the function interval; this slice performs no function discovery/extent
//     recovery);
//   - code_base == function_ea;
//   - code is non-empty and ends with exactly one near ret/ret imm16 with no
//     trailing bytes.
//
// Accepted forms (closed table; everything else is a Diagnostic):
//   structural (skipped, no guest ESP/EBP live-in/exit-write fact):
//     nop (single-byte 0x90), push ebp, pop ebp, mov ebp,esp, mov esp,ebp,
//     sub esp,imm8/imm32, leave, ret, ret imm16
//   value (32-bit GPR):
//     mov r32,r32, mov r32,imm32,
//     add/sub/and/or/xor r32,r32 or r32,imm.
// cmp/test, direct branches, calls, memory operands, 8/16/64-bit forms,
// x87/SSE/MMX, rep/lock/segment prefixes, trap/int and all other forms are
// rejected. Decode/classification use the existing decode_instruction and
// classify_v1.
//
// Frame forms: structural forms are skipped for register facts. If any of
// push/pop ebp, mov ebp,esp, mov esp,ebp, sub esp,imm or leave is present, the
// result reports stack_base_model=Unknown and frame_unknown=true (no frame
// analysis / 05 FramePlan here). A pure value/nop + ret leaf reports
// NoStackAccess/frame_unknown=false. A bare ret is not a structural frame.
//
// Undefined reads are NOT failures here: the first read of a GPR before any
// write is recorded in entry_live_in. The zeroing idioms xor r,r and sub r,r
// (same non-ESP/EBP 32-bit GPR on both sides) read neither operand; they only
// write the destination. Writing any non-ESP/EBP GPR is allowed and recorded in
// exit_writes (EBX/ESI/EDI included); this is not the codegen leaf's restricted
// write set.
//
// Diagnostics use the shared age/contracts/diagnostic.h shape with
// phase="analyze" and the design 03 §5.1 codes (gen.decode_error,
// gen.op_unclassified, gen.form_unsupported, gen.esp_unsupported,
// gen.layout_mismatch). A zero function_ea is gen.layout_mismatch
// (form=function_ea). On failure *out is left completely untouched; on success
// *out is replaced (all fields set by this analyzer, scope=V1StraightLineLeaf)
// and *diagnostic is left untouched.
bool analyze_leaf_facts(std::span<const u8> code, guest_ea code_base,
                        guest_ea function_ea, AbiFacts* out,
                        Diagnostic* diagnostic);

}  // namespace age::engine::codegen
