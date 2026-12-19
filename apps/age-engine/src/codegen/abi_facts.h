// Module 03 slice S1b: minimal V1 straight-line leaf AbiFacts (machine facts)
// plus the probe-only V2 simple-frame scope.
//
// This is an analysis library only. It does not infer an ABI, build a
// GuestAbi, discover functions/extents, build a CFG/SSA, analyze flags, or
// emit code. It records the small, explicit machine-fact subset that module 02
// can consume for a straight-line V1 leaf or a probe-only V2 simple frame.
//
// IMPORTANT: this is NOT a complete S1 AbiFacts. Only the fields declared
// below are analyzed. Design 03/02 fields that are deliberately NOT present
// (and must not be treated as "none"/empty facts) include:
//   tail_targets, byval_copy_shape, flags_cross_call, address_taken,
//   function_pointer_uses. The newer EhFrameCfgFacts scope (appended below)
//   adds call_sites, frame_local_aliases, return_outputs and eh_region; the
//   older V1/V2/V3 scopes leave those appended fields empty (unanalyzed).
// V1 supports only NoStackAccess/Unknown (and rejects memory operands); the
// V2 probe-only scopes add EbpFrame for a standard EBP frame with positive
// [ebp+disp] stack-argument reads, and the V2 memory scope additionally
// accepts read-only general 32-bit [base+disp] reads (still not a general
// memory analysis). No other frame model is analyzed. V1 rejects all forms
// that would require the absent facts (calls, branches/tail jumps, memory
// operands, EH/trap/FP/SSE/MMX, etc.); V2 accepts only its own closed table
// and is not a general frame/memory analysis. Consumers must treat absent
// facts as unanalyzed/unknown, never as evidence of absence. In particular,
// exit_writes is not a substitute for the full per-return
// return-output/definition-source facts of a complete S1 AbiFacts.
#pragma once

#include <span>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// The analyzed scope is explicit so a consumer cannot mistake this subset for
// the complete S1 AbiFacts. A default-constructed AbiFacts is Unanalyzed; only
// a successful analyze_leaf_facts call sets V1StraightLineLeaf, only a
// successful analyze_v2_simple_frame_facts call sets V2SimpleFrameLeaf, only
// analyze_v2_memory_facts sets V2MemoryLeaf, only analyze_v2_flag_facts sets
// V2FlagLeaf, only analyze_v2_i64_facts sets V2I64Leaf, only
// analyze_v2_shift_facts sets V2ShiftLeaf, only analyze_v2_fp_facts sets
// V2FpLeaf, only analyze_v2_write_facts sets V2WriteLeaf, only
// analyze_v2_this_facts sets V2ThisLeaf, only analyze_v2_fastcall_facts sets
// V2FastcallLeaf, and only analyze_v3_cfg_facts sets V3CfgLeaf.
enum class AbiFactsScope : u8 {
    Unanalyzed = 0,
    V1StraightLineLeaf,
    // Probe-only V2 simple frame: standard EBP prologue/epilogue, stack
    // argument reads at positive EBP displacements, 32-bit GPR value forms,
    // and div with a stack-argument divisor (EDX high half provably zero).
    // This is NOT a general EBP frame analysis and NOT a 05 FramePlan.
    V2SimpleFrameLeaf,
    // Probe-only V2 memory simple frame: the same standard EBP frame and
    // stack-argument reads (one [ebp+8] or two [ebp+8]/[ebp+0Ch] slots),
    // plus read-only general guest memory reads: 32-bit
    // (mov r32,[base+disp] and add/sub/and/or/xor r32,[base+disp] with a
    // non-frame base GPR, no index) and 8-bit
    // (movzx r32, byte ptr [base+disp] with the same base shape). No div, no
    // memory writes, no branches/calls, no locals/LEA/address-taking, no 05
    // FramePlan. This is a narrow probe-only extension, NOT general guest
    // memory or a complete 03 S2/S3.
    V2MemoryLeaf,
    // Probe-only V2 flag straight-line leaf: the standard EBP frame with
    // exactly two 32-bit EBP-relative stack-argument reads ([ebp+8]/[ebp+0Ch]),
    // read-only 32-bit guest memory reads (mov r32,[base+disp] and cmp/test
    // with a read-only memory operand), mov/cmp/test/sbb/neg/lea, and one plain
    // return. Only CF/ZF are tracked: sbb reads CF and cmp/test/sbb/neg write
    // CF/ZF. No branches/CFG, calls, memory writes, locals, movzx,
    // add/sub/and/or/xor, div, FP/SSE/MMX, prefixes, EH or 05 FramePlan. LEA
    // is 32-bit arithmetic only (base + index*scale + disp) and never produces
    // a memory read or an address-taken fact.
    V2FlagLeaf,
    // Probe-only V2 I64 straight-line leaf: the standard EBP frame with one
    // 32-bit EBP-relative stack-argument read ([ebp+8]), callee-saved
    // ESI/EDI guest save/restore, read-only 32-bit [base+disp] and 8-bit
    // movzx byte [base+disp] guest memory reads, 32-bit GPR
    // mov/movzx/cdq/shl/shld/or, and one plain return. The return is defined
    // by both EAX and EDX (EDX:EAX / I64). No branches/calls/memory writes/
    // div/FP/SSE/MMX/prefixes/EH or 05 FramePlan. Flags written by shl/shld/or
    // are facts only and are never consumed by this scope. This is a narrow
    // probe-only scope, NOT general 03 S2/S3.
    V2I64Leaf,
    // Probe-only V3 CFG leaf: a standard EBP frame with three 32-bit
    // EBP-relative stack-argument reads, callee-saved ESI/EDI guest
    // save/restore, general read-only 32-bit and 8-bit guest memory reads,
    // integer value/flags forms (mov/movzx/add/sub/and/or/xor/cmp/test/sar),
    // direct in-function conditional/unconditional branches, loops, and
    // multiple normal returns. No calls, memory writes, locals, LEA/address
    // taking, FP/SSE/MMX, rep/lock/segment prefixes, EH or 05 FramePlan.
    // This is a narrow probe-only CFG scope, NOT a complete 03 S2/S3.
    V3CfgLeaf,
    // Probe-only V2 memory+shift straight-line leaf: the standard EBP frame
    // with exactly one 32-bit EBP-relative stack-argument read ([ebp+8]),
    // read-only 32-bit [base+disp] and 8-bit movzx byte [base+disp] guest
    // memory reads, 32-bit GPR mov/movzx/shl (imm8 count, masked by 0x1F)/or,
    // and one plain I32/EAX return. Writes are limited to EAX/ECX/EDX. No
    // branches/calls/memory writes/div/FP/SSE/MMX/prefixes/EH or 05 FramePlan.
    // Flags written by shl/or are facts only and are never consumed by this
    // scope. This is a narrow probe-only scope, NOT general 03 S2/S3.
    V2ShiftLeaf,
    // Probe-only V2 FP leaf: the standard EBP frame with exactly one 32-bit
    // EBP-relative stack-argument slot ([ebp+8]), 32-bit GPR mov/and/or with
    // writes limited to EAX/ECX/EDX, the closed arg-slot write
    // `mov [ebp+8],r32` (modeled as a local, NOT guest memory), and exactly one
    // x87 `fld dword ptr [ebp+arg]` whose ST0 value is the double (F64)
    // return. exit_writes records the real EAX push and the ST0 write; the
    // arg-slot write is not a guest memory write. No general guest memory,
    // fenv, x87 arithmetic/stack operations, branches/calls/locals/LEA/
    // address-taking/div/SSE/MMX/prefixes/EH or 05 FramePlan. Flags written by
    // and/or are facts only and are never consumed by this scope. The `fld`
    // float-to-double widening is exact and independent of x87 precision/
    // rounding control; this is a narrow probe-only scope, NOT general 03
    // S2/S3 and NOT a complete 09 FP/x87 model.
    V2FpLeaf,
    // Probe-only V2 write/zeroing straight-line leaf: the standard EBP frame
    // with exactly one 32-bit EBP-relative stack-argument read ([ebp+8]),
    // 32-bit GPR mov r32,r32/imm, the zeroing idiom xor r,r, and 32-bit
    // general guest memory writes `mov [base+disp], r32` (non-frame 32-bit
    // base, no index). Writes are limited to EAX/ECX/EDX plus guest memory;
    // memory_writes records each store (base GPR, u32-normalized displacement,
    // width, instruction EA). No general guest memory reads, branches/calls/
    // CFG/div/locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH or 05
    // FramePlan. Flags written by xor are facts only and never consumed.
    // This is a narrow probe-only scope, NOT general 03 S2/S3.
    V2WriteLeaf,
    // Probe-only V2 write/read (stdcall copy) straight-line leaf: the standard
    // EBP frame with exactly two 32-bit EBP-relative stack-argument reads
    // ([ebp+8]/[ebp+0Ch]), one read-only 32-bit general guest memory read
    // `mov r32,[base+disp]` (a0+0Ch style, non-frame base, no index), one
    // 32-bit general guest memory write `mov [base+disp],r32` (a1 style), the
    // zeroing idiom xor r,r, and one `ret imm16` with ret_imm_bytes == 8 (the
    // guest stdcall cleanup metadata; no guest stack operations are generated).
    // Writes are limited to EAX/ECX/EDX plus guest memory. There are no
    // branches/calls/CFG/div/locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH
    // and no 05 FramePlan. Flags written by xor are facts only and never
    // consumed. memory_reads/memory_writes record the one read and one write;
    // entry_live_in must be empty (read-before-write of any GPR, including
    // EBX/ESI/EDI, is rejected here); the caller-side ABI inference derives
    // CleanupOwner::Callee from the ret_imm and the two 32-bit stack
    // parameters. This is a narrow probe-only scope, NOT general 03 S2/S3.
    V2WriteReadLeaf,
    // Probe-only V2 thiscall straight-line leaf: the standard EBP frame with
    // exactly two 32-bit EBP-relative stack-argument reads
    // ([ebp+8]/[ebp+0Ch]), ECX as the incoming this pointer used as the base
    // of exactly two 32-bit general guest memory writes
    // `mov [ecx+disp],r32` (ECX is the only entry live-in; no other register
    // parameter), no general guest memory read, no branches/calls/CFG/div/
    // locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH and no 05 FramePlan.
    // Writes are limited to EAX/ECX/EDX plus guest memory. The ret imm16 is
    // 8 (thiscall Callee cleanup metadata; no guest stack operations are
    // generated). memory_writes records the two stores; normal return has
    // ret_imm_bytes 8. This is a narrow probe-only scope, NOT general 03
    // S2/S3.
    V2ThisLeaf,
    // Probe-only V2 single-ECX frameless CFG leaf: no EBP frame, no stack, no
    // guest memory, no calls/FP/SSE/MMX/EH and no callee-saved registers. The
    // one incoming ECX register value is the single Register ECX parameter
    // (entry_live_in == {ECX}); it is used as a typed value and may be
    // modified by the loop body. Accepted value/flag forms are 32-bit
    // EAX/ECX/EDX mov/test/and/add/inc/shr, the zeroing idiom xor r,r, direct
    // in-function jmp/jcc with CF/ZF conditions, nop and ret. This scope's
    // facts are frameless: stack_base_model == NoStackAccess and
    // frame_unknown == false (not an EBP frame). It records CFG blocks/branches
    // and CF/ZF flags for liveness; flags are not ABI inputs or outputs.
    // This probe-only scope is the single Register ECX parameter equivalence
    // class: a single-argument fastcall and a zero-stack thiscall behave
    // identically and are not distinguished here; general call-site/method-slot
    // classification is not implemented. 02 sets is_this=false,
    // this_unused=false (the target reads ECX) and this_loc absent in the
    // canonical ABI; this_loc/this_unused are metadata, not AbiKey fields.
    // This is a narrow probe-only scope, NOT general 03 S2/S3.
    V2FastcallLeaf,
    // Standard C++ EH-frame facts scope (03-M1b). Requires the standard C++ EH
    // frame prologue (`push ebp; mov ebp,esp; push -1; push handler;
    // mov r,fs:[0]; push r; ...; lea r,[ebp+neg]; mov fs:[0],r`), accepts
    // opaque direct/register/memory calls (recorded in call_sites only, never
    // as ABI evidence), general memory, locals/LEA, direct branches/loops and
    // multiple normal returns, and accepts only caller-supplied normal code
    // windows (gaps are never decoded). It produces the appended
    // call_sites/frame_local_aliases/return_outputs/eh_region facts and does
    // not infer an ABI, build a FunctionEntry or emit code. It is NOT a
    // general EH lowering scope and has no 05 FramePlan or 06 EhEmitPlan.
    EhFrameCfgFacts,
    // Projection provenance only (03 R2 S1a): the canonical FunctionFacts
    // produced by the unified shared analyze_function path and projected by
    // abi_facts_from_analysis. Consumers that use the generic 02 adapter do
    // not dispatch on scope; the older V1/V2/V3/EH legacy wrappers keep their
    // own provenance checks.
    UnifiedFunction,
};

// Frame model facts. V1 only produces NoStackAccess/Unknown; V2 produces
// EbpFrame for the probe-only standard `push ebp; mov ebp,esp; ...; pop ebp;
// ret` shape. EBP/ESP/FPO/fuzzy-sp/EH-prologue models beyond this are not
// invented here.
enum class StackBaseModel : u8 {
    // Only a pure value/nop + ret leaf (no structural frame form) gets this.
    // The analyzer rejects every explicit memory operand, so no stack/local
    // memory access is present. Ret alone is not a structural frame form.
    NoStackAccess = 0,
    // Any structural frame form was seen in a V1 facts analysis (push/pop ebp,
    // mov ebp,esp, mov esp,ebp, sub esp,imm, leave). V1 performs no 03 frame
    // analysis and has no 05 FramePlan, so the frame model is unknown
    // (frame_unknown=true); it is not a claim of "no stack access".
    Unknown,
    // Probe-only V2 simple frame: the standard EBP frame was analyzed; stack
    // argument reads are recorded as EBP-relative displacements. There is no
    // 05 FramePlan, no locals/alloca, and no general guest memory.
    EbpFrame,
};

// One normal return site. This V1 slice only accepts a final near ret/ret
// imm16, so tail_jump is always false when facts exist.
struct NormalReturn {
    guest_ea ea = 0;
    u16 ret_imm_bytes = 0;
    bool tail_jump = false;

    friend bool operator==(const NormalReturn&, const NormalReturn&) = default;
};

// A stack-argument read fact. V1 always leaves stack_arg_reads empty because
// memory/stack reads are rejected. V2 records reads of the standard EBP frame
// stack arguments; there is no concrete guest EBP value at build time, so the
// slot address is recorded EBP-relative (`ebp_relative` + positive `ebp_disp`,
// e.g. [ebp+8] -> 8). `address` stays 0 for V2 (no concrete guest EA).
struct StackArgRead {
    guest_ea address = 0;
    u8 width_bits = 0;
    bool written_before_read = false;
    bool byval_copy = false;
    bool object_field = false;
    // V2 simple-frame slot identity: address == EBP + ebp_disp, disp >= 8 and
    // 4-byte aligned. False/0 for V1 (which never records a read).
    bool ebp_relative = false;
    u32 ebp_disp = 0;

    friend bool operator==(const StackArgRead&, const StackArgRead&) = default;
};

// One probe-only V2 general guest memory write fact (`mov [base+disp], r32`).
// `base` is a non-frame 32-bit GPR read by the instruction (not an immediate
// concrete EA); `disp` is the signed 32-bit displacement normalized as a u32
// (negative displacements wrap, matching the generated 32-bit EA arithmetic).
// `width_bits` is the store width (32 in this closed scope). V1/V2 other scopes
// leave memory_writes empty (general guest memory writes are rejected there).
struct MemoryWrite {
    guest_ea ea = 0;       // instruction EA
    abi::Reg base = abi::Reg::NONE;
    u32 disp = 0;
    u8 width_bits = 0;
    // P5 shared index addressing facts: false/NONE/1 for the older fixed
    // [base+disp] scopes. When true, the effective address is
    // base + index*scale + disp with u32-wrapping arithmetic.
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;

    friend bool operator==(const MemoryWrite&, const MemoryWrite&) = default;
};

// One probe-only V2 write/read (stdcall copy) general guest memory read fact
// (`mov r32,[base+disp]`). `base` is a non-frame 32-bit GPR, `disp` is the
// signed 32-bit displacement normalized as a u32, `width_bits` is the read
// width (32 in this closed scope), and `ea` is the instruction EA. V2
// write/read fills memory_reads; all older scopes leave it empty (they record
// no general read facts and reject guest memory reads or handle them only in
// the V2 memory scope, which does not populate this field).
struct MemoryRead {
    guest_ea ea = 0;       // instruction EA
    abi::Reg base = abi::Reg::NONE;
    u32 disp = 0;
    u8 width_bits = 0;
    // P5 shared index addressing facts: false/NONE/1 for the older fixed
    // [base+disp] scopes. When true, the effective address is
    // base + index*scale + disp with u32-wrapping arithmetic.
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;

    friend bool operator==(const MemoryRead&, const MemoryRead&) = default;
};

// A callee-saved guest register saved by `push` and restored by `pop` on
// normal paths. V1/V2 leave saved_restored empty (not analyzed). In V3 the
// save must happen before any write to the register, and the restored register
// must not be used again; such registers are NOT listed in exit_writes.
struct SavedRestored {
    abi::Reg reg = abi::Reg::NONE;
    guest_ea save_ea = 0;
    std::vector<guest_ea> restore_eas;

    friend bool operator==(const SavedRestored&, const SavedRestored&) = default;
};

// One V3 CFG basic block. begin/end are guest EAs (half-open); successors are
// the EAs of successor block begins (all inside the function). V1/V2 leave
// cfg_blocks empty (CFG not analyzed).
struct CfgBlockFact {
    guest_ea begin = 0;
    guest_ea end = 0;
    std::vector<guest_ea> successors;

    friend bool operator==(const CfgBlockFact&, const CfgBlockFact&) = default;
};

// One V3 direct control-transfer instruction. conditional=false for a direct
// jmp; cond is Cond::None for an unconditional branch. V1/V2 leave branches
// empty.
struct BranchFact {
    guest_ea ea = 0;
    guest_ea target = 0;
    bool conditional = false;
    Cond condition = Cond::None;

    friend bool operator==(const BranchFact&, const BranchFact&) = default;
};

// ---------------------------------------------------------------------------
// EhFrameCfgFacts (03-M1b): appended fact types.
// ---------------------------------------------------------------------------

// Target form of one opaque call site. No target bytes are read and no target
// ABI/call semantics are inferred here.
enum class CallTargetKind : u8 { Direct = 0, Register, Memory };

// One known call argument slot (03 R2 canonical call_sites schema). `kind`
// is the existing push-cluster source vocabulary; later slices may append
// kinds without changing the existing values. `source_ea` is the push
// instruction EA, `width_bits` is the guest stack-slot width, and
// `stack_off` is relative to callee arg0 (the last push is 0); `args` is in
// guest stack order.
struct CallArgFact {
    enum class Kind : u8 { Gpr, Imm32 };
    Kind kind = Kind::Gpr;
    Gpr32 gpr = Gpr32::Eax;
    u32 imm = 0;
    guest_ea source_ea = 0;
    u8 width_bits = 32;
    u32 stack_off = 0;
};

struct CallReturnUseFact {
    abi::Reg reg = abi::Reg::NONE;
    guest_ea use_ea = 0;
};

// One opaque call site, in instruction order. `caller_saved_writes` is the
// conservative x86 baseline clobber set {EAX,ECX,EDX}; it never contains
// EBX/ESI/EDI/EBP/ESP and is NOT part of exit_writes. `target_has_base` /
// `target_base` / `target_has_index` / `target_index` / `target_scale` /
// `target_disp` describe a Memory target; target_disp is the signed 32-bit
// displacement (the u32-normalized absolute EA when there is no base/index).
//
// R2 S1a appends the unified call-site fields consumed by the R3 resolver:
// args in guest stack order (direct/register/memory sites share the adjacent
// body-push cluster rule), immediate cleanup after the call, the fallthrough
// instruction EA, an EH-funclet marker, and a return-consumption placeholder
// (empty / not analyzed by default; nothing is invented here).
struct CallSiteFact {
    guest_ea ea = 0;
    CallTargetKind kind = CallTargetKind::Direct;
    guest_ea target_ea = 0;
    abi::Reg target_reg = abi::Reg::NONE;
    bool target_has_base = false;
    abi::Reg target_base = abi::Reg::NONE;
    bool target_has_index = false;
    abi::Reg target_index = abi::Reg::NONE;
    u8 target_scale = 1;
    std::int32_t target_disp = 0;
    abi::RegSet caller_saved_writes;

    std::vector<CallArgFact> args;
    bool has_cleanup = false;
    guest_ea cleanup_ea = 0;
    u32 cleanup_bytes = 0;
    guest_ea fallthrough_ea = 0;
    bool in_eh_funclet = false;
    std::vector<CallReturnUseFact> return_consumed;
    bool return_consumption_analyzed = false;
};

// ---------------------------------------------------------------------------
// Canonical frame/LEA/segment access facts (03 R2 S1a; design M2).
//
// These are the single canonical declarations for 03 facts. The 05
// threads::FrameAccessFact type in threads/frame_plan.h is a distinct fixed
// 05 input type (no index/scale/dynamic fields); frame_access_bridge converts
// Fixed/ProvenEnvelope facts to that type and reports unresolved facts
// explicitly.
// ---------------------------------------------------------------------------

enum class FrameAccessKind : u8 {
    Read,             // read [base+disp, +width)
    Write,            // write
    ReadModifyWrite,  // read-modify-write
    AddressFormed,    // lea/take-address; no memory access but address formed
    EspCapture,       // mov [ebp+disp], esp; disp is the slot
    EspRelative,      // [esp+...] access; fail-closed in the 05 contract
};

enum class FrameAccessResolution : u8 {
    Fixed = 0,         // exact fixed EBP-relative access
    ProvenEnvelope,    // index/dynamic access with a proven envelope
    DynamicUnresolved, // index/dynamic access without a proven envelope
};

struct FrameAccessFact {
    guest_ea source_ea = 0;          // source instruction EA
    FrameAccessKind kind = FrameAccessKind::Read;
    abi::Reg base = abi::Reg::EBP;   // this vector is EBP-based
    std::int32_t disp = 0;           // static displacement
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;
    u8 width_bits = 0;               // 8/32; LEA address width is 32
    FrameAccessResolution resolution = FrameAccessResolution::Fixed;
    bool dynamic_address = false;    // index or unresolved ESP driven
    bool fail_closed = false;        // DynamicUnresolved/EspRelative/unproven
    bool has_envelope = false;       // valid for ProvenEnvelope
    std::int32_t envelope_low_disp = 0;
    u32 envelope_span_bytes = 0;
    bool esp_value_known = false;    // EspCapture
    std::int32_t esp_value_disp = 0;
    bool stack_arg = false;          // no-index 4-byte-aligned disp >= 8
};

struct LeaFact {
    guest_ea site_ea = 0;
    abi::Reg dst = abi::Reg::NONE;
    bool has_base = false;
    abi::Reg base = abi::Reg::NONE;
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;
    std::int32_t disp = 0;
    bool ebp_relative = false;
    bool stack_arg = false;
    std::int32_t ebp_disp = 0;
};

struct SegmentAccessFact {
    enum class Segment : u8 { Fs, Gs, Other };
    enum class Access : u8 { Read, Write };
    guest_ea site_ea = 0;
    Segment segment = Segment::Fs;
    Access access = Access::Read;
    u32 offset = 0;
    u8 width_bits = 0;
    abi::Reg reg = abi::Reg::NONE;
    bool eh_node = false;
};

// EBP-relative LEA address-taking fact, grouped by (disp,index,scale,stack_arg).
// lea_eas is ascending and deduplicated. stack_arg is true only for a
// no-index, 4-byte-aligned, disp>=8 32-bit EBP-relative LEA (a stack-argument
// slot address). arg_address_taken stays empty for this scope: there is no
// concrete guest EA for an EBP-relative address.
struct FrameLocalAlias {
    std::int32_t ebp_disp = 0;
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;
    bool stack_arg = false;
    std::vector<guest_ea> lea_eas;
};

// Last-writer classification of one non-frame GPR at a normal return.
enum class ReturnSourceKind : u8 {
    Incoming = 0,   // never written by this function (incoming/undefined)
    PrologueSetup,  // only the EH/GS/node frame setup wrote it
    Explicit,       // last writer is a non-call explicit body instruction
    CallResult,     // last writer is an opaque call (caller-saved clobber)
    Mixed           // last writers differ across paths
};

struct ReturnOutputFact {
    guest_ea ret_ea = 0;
    abi::Reg reg = abi::Reg::NONE;  // EAX/ECX/EDX/EBX/ESI/EDI (non-frame GPR)
    ReturnSourceKind source = ReturnSourceKind::Incoming;
    guest_ea source_ea = 0;  // non-zero only when the last writer EA agrees
    bool fully_defined = false;  // 32-bit must-defined at the return
};

// Raw standard C++ EH frame-prologue facts (identity anchors, not ownership or
// entry conclusions). handler_push_imm is the raw pushed immediate.
struct EhFramePrologueFacts {
    guest_ea push_minus_one_ea = 0;
    guest_ea push_handler_ea = 0;
    u32 handler_push_imm = 0;
    guest_ea fs0_read_ea = 0;
    guest_ea fs0_push_ea = 0;
    guest_ea node_lea_ea = 0;
    std::int32_t node_ebp_disp = 0;
    guest_ea fs0_write_ea = 0;
    guest_ea esp_capture_ea = 0;
    std::int32_t esp_capture_ebp_disp = 0;
};

// The caller-supplied non-normal window role tag. Recorded only; it never
// selects analysis behavior.
enum class EhFactsExclusionKind : u8 {
    Unspecified = 0,
    Handler,
    CleanupAction,
    Continuation,
    HandlerStub,
    Funclet,
    Other
};

// One half-open [begin,end) non-normal range supplied by the caller.
struct EhFactsExclusion {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive; begin < end
    EhFactsExclusionKind kind = EhFactsExclusionKind::Unspecified;
};

struct EhRegionFacts {
    bool has_eh_frame_prologue = false;
    EhFramePrologueFacts prologue;
    std::vector<abi::CodeRange> normal_code_windows;  // actually analyzed
    std::vector<EhFactsExclusion> excluded_ranges;    // sorted/dedup, roles kept
};

// Input code windows for analyze_eh_frame_facts. At least one of the two spans
// must be non-empty:
//   - normal_code_windows non-empty: authoritative normal code windows with
//     the 03-multirange contract (non-empty, NormalBody, begin<end, sorted and
//     disjoint, first.begin == function_ea, last.end == function_ea+code.size()).
//   - normal_code_windows empty: the non-normal ranges are subtracted from the
//     hull to derive the normal windows; function_ea must not be covered and
//     the result must be non-empty.
//   - both non-empty: the normal windows win; every exclusion must be disjoint
//     from every normal window (overlap is a configuration error).
// Exclusion roles are recorded only. The two spans are borrowed for the call.
struct EhFrameFactsInputs {
    std::span<const abi::CodeRange> normal_code_windows;
    std::span<const EhFactsExclusion> non_normal_ranges;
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

    // V1: always empty. V2/V3: EBP-relative stack-argument reads.
    std::vector<StackArgRead> stack_arg_reads;
    // V2 write scope: general guest memory writes in instruction order. V1 and
    // the other V2/V3 scopes reject general guest memory writes, so they leave
    // this empty.
    std::vector<MemoryWrite> memory_writes;
    // V2 write/read scope: general guest memory reads in instruction order.
    // Only V2WriteReadLeaf fills this; other scopes leave it empty (V2 memory
    // tests/records no general read facts here).
    std::vector<MemoryRead> memory_reads;
    // V1/V2/V3: address-taken stack arguments/arg area (always empty in the
    // closed scopes: no lea/address-taking is accepted).
    std::vector<guest_ea> arg_address_taken;

    // V3 CFG facts; V1/V2 leave these empty/zero (CFG not analyzed).
    std::vector<SavedRestored> saved_restored;
    std::vector<CfgBlockFact> cfg_blocks;
    std::vector<BranchFact> branches;
    // Flags consumed by V3 direct jcc instructions (CF/ZF only in this
    // closed scope) and flags defined by accepted integer forms. CFG not
    // analyzed in V1/V2 => both 0.
    FlagsMask flags_read = 0;
    FlagsMask flags_written = 0;

    // Appended for EhFrameCfgFacts (03-M1b). Empty/zero/default for all older
    // scopes (unanalyzed, not evidence of absence).
    std::vector<CallSiteFact> call_sites;
    std::vector<FrameLocalAlias> frame_local_aliases;
    std::vector<ReturnOutputFact> return_outputs;
    EhRegionFacts eh_region;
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

// Probe-only V2 simple-frame straight-line leaf facts (design 03 S1 subset).
//
// This is a distinct closed scope (AbiFactsScope::V2SimpleFrameLeaf), not a
// relaxation of the V1 analyzer. It accepts exactly the standard EBP frame
// shape `push ebp; mov ebp,esp; <straight-line body>; pop ebp; ret/ret imm16`
// where the body is 32-bit GPR mov/add/sub/and/or/xor, nop,
// `mov r32,[ebp+positive_disp]` stack-argument reads, `div [ebp+positive_disp]`
// with the EDX high half provably zero (zeroing idiom / mov edx,0), plus the
// frame instructions. Writes are limited to EAX/ECX/EDX; no memory writes,
// locals, branches, calls, cmp/test, narrow/wide forms, x87/SSE/MMX, prefixes
// or non-standard frames are accepted. It is NOT a general EBP frame analysis,
// NOT 05 FramePlan/alloca/local-address-taken, and does NOT implement general
// guest memory.
//
// On success the facts are: scope=V2SimpleFrameLeaf, stack_base_model=EbpFrame,
// frame_unknown=false, entry_live_in (GPRs read before any write, including
// div's EAX/EDX reads when not yet written), exit_writes (all written non-frame
// GPRs; for the probe target EAX and EDX), one normal return with its plain
// ret imm, stack_arg_reads with EBP-relative slots (deduplicated by
// disp/width, in first-read order), arg_address_taken empty (no lea/address
// taking in this closed table). Div flags are never treated as a return value.
//
// Frame order is enforced here (not by the classifier alone): the first two
// instructions must be push ebp / mov ebp,esp, the epilogue must be pop ebp /
// ret and must end the range, and no structural form may appear in the body.
// Decode/classification use the existing decode_instruction and
// classify_v2_simple_frame.
//
// Diagnostics use the shared age/contracts/diagnostic.h shape with
// phase="analyze" and the design 03 §5.1 codes (gen.decode_error,
// gen.op_unclassified, gen.form_unsupported, gen.esp_unsupported,
// gen.layout_mismatch). A zero function_ea / code_base mismatch is
// gen.layout_mismatch. On failure *out is untouched; on success *out is
// replaced and *diagnostic is untouched.
bool analyze_v2_simple_frame_facts(std::span<const u8> code,
                                   guest_ea code_base, guest_ea function_ea,
                                   AbiFacts* out, Diagnostic* diagnostic);

// Probe-only V2 memory simple-frame facts (a distinct closed scope).
//
// Same standard EBP frame, stack-argument slots and write restriction as
// analyze_v2_simple_frame_facts, plus read-only general guest memory reads
// through classify_v2_memory: 32-bit `mov r32,[base+disp]` and
// `add/sub/and/or/xor r32,[base+disp]`, and the 8-bit zero-extension form
// `movzx r32, byte ptr [base+disp]`, where base is a non-frame 32-bit GPR,
// there is no index, and the address width is 32 bits. A [base+disp] read is
// NOT a stack argument: only the closed [ebp+positive] slots are recorded in
// stack_arg_reads (one [ebp+8] slot or both [ebp+8]/[ebp+0Ch]). The base GPR
// is recorded as a read (entry_live_in if not yet written); the destination
// is recorded as written. div is rejected in this scope (the V2 simple-frame
// scope owns div); memory writes, locals, indexed/segment/narrow forms,
// branches/calls and FP/SSE/MMX are rejected. General memory reads are
// accepted but are not represented as a separate fact field in this subset
// (like div in the simple-frame scope); codegen re-decodes the same bytes.
//
// On success: scope=V2MemoryLeaf, stack_base_model=EbpFrame,
// frame_unknown=false, entry_live_in/exit_writes from the actual register
// reads/writes, one normal return with its plain ret imm, stack_arg_reads
// with only the EBP-relative slots. On failure *out is untouched; on success
// *diagnostic is untouched. Diagnostics use the same shared shape/codes as
// the V2 simple-frame analyzer.
bool analyze_v2_memory_facts(std::span<const u8> code, guest_ea code_base,
                             guest_ea function_ea, AbiFacts* out,
                             Diagnostic* diagnostic);

// Probe-only V2 flag straight-line leaf facts (a distinct closed scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`) with exactly two 32-bit EBP-relative stack-argument reads at
// [ebp+8]/[ebp+0Ch] (both required, no other slot), read-only 32-bit guest
// memory reads (`mov r32,[base+disp]`, and cmp/test with a memory operand),
// 32-bit GPR mov/cmp/test/sbb/neg, and 32-bit LEA arithmetic
// (`base + index*scale + disp`, no guest memory read). Writes are limited to
// EAX/ECX/EDX. Only CF/ZF are tracked: cmp/test/sbb/neg define CF/ZF, sbb
// reads CF (which must be must-defined earlier on the straight-line path),
// and there are no conditional branches. The scope rejects calls, memory
// writes, branches/CFG, movzx, add/sub/and/or/xor, div, locals, address-taken
// arguments, FP/SSE/MMX/x87, prefixes, EH and 05 FramePlan. LEA never
// produces a memory read/address-taken fact.
//
// On success: scope=V2FlagLeaf, stack_base_model=EbpFrame,
// frame_unknown=false, entry_live_in/exit_writes from actual non-frame GPR
// reads/writes, exactly one normal return at the final ret, stack_arg_reads
// = the two EBP slots, arg_address_taken empty, flags_read = CF for sbb,
// flags_written = CF/ZF for cmp/test/sbb/neg. Failure leaves *out untouched;
// success leaves *diagnostic untouched. Diagnostics use the shared shape and
// design 03 §5.1 codes.
bool analyze_v2_flag_facts(std::span<const u8> code, guest_ea code_base,
                           guest_ea function_ea, AbiFacts* out,
                           Diagnostic* diagnostic);

// Probe-only V3 CFG leaf facts (a distinct closed scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`), exactly three 32-bit EBP-relative stack-argument reads at
// [ebp+8]/[ebp+0Ch]/[ebp+10h], callee-saved ESI/EDI guest save/restore
// (`push esi/edi` before any write, `pop edi/esi` restoring them and no later
// use), read-only general 32-bit and 8-bit guest memory reads, integer value
// and flags forms (mov/movzx/add/sub/and/or/xor/cmp/test/sar), and direct
// in-function jcc (B/Ae/E/Ne/Be/A only; flags CF/ZF) plus direct in-function
// jmp. There are two normal returns (both plain ret with ret_imm 0), both
// reachable. Calls, memory writes, locals/LEA/address-taking, other
// structures, FP/SSE/MMX, rep/lock/segment prefixes, EH, out-of-range or
// non-instruction branch targets, unreachable code, unknown jcc conditions and
// unsupported forms are loud Diagnostics.
//
// On success: scope=V3CfgLeaf, stack_base_model=EbpFrame, frame_unknown=false,
// entry_live_in empty (saved callee-saved pushes are saves, not incoming
// parameter uses), exit_writes = EAX/ECX/EDX for the probe target (saved/
// restored ESI/EDI excluded), normal_returns = the two ret sites,
// stack_arg_reads = the three slots in first-read order, saved_restored =
// ESI/EDI with their save/restore EAs, cfg_blocks/branches, and flags_read/
// flags_written. The V3 CFG is built from direct branch targets inside the
// function; every code byte must decode and every block must be reachable.
// Failure leaves *out untouched; success leaves *diagnostic untouched.
bool analyze_v3_cfg_facts(std::span<const u8> code, guest_ea code_base,
                          guest_ea function_ea, AbiFacts* out,
                          Diagnostic* diagnostic);


// Probe-only V2 I64 straight-line leaf facts (a distinct closed scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`), exactly one 32-bit EBP-relative stack-argument read at [ebp+8],
// callee-saved ESI/EDI guest save/restore (`push esi/edi` before any write to
// that register, LIFO-matched `pop edi/esi`, no later use), read-only 32-bit
// [base+disp] and 8-bit `movzx r32, byte ptr [base+disp]` guest memory reads,
// 32-bit GPR mov/movzx/cdq/shl/shld/or, and one plain return. Writes are
// limited to EAX/ECX/EDX/ESI/EDI. There are no branches/calls/memory writes/
// locals/LEA/address-taking/div/FP/SSE/MMX/prefixes/EH and no 05 FramePlan.
// shl/shld/or flags are recorded in flags_written but no accepted instruction
// reads flags; the return is EDX:EAX (EAX and EDX must both be defined at the
// return).
//
// On success: scope=V2I64Leaf, stack_base_model=EbpFrame, frame_unknown=false,
// entry_live_in/exit_writes from actual non-frame GPR reads/writes
// (saved/restored ESI/EDI are not exit_writes; unsaved ESI/EDI writes remain
// honest clobbers), normal_returns = the single plain ret, stack_arg_reads =
// the [ebp+8] read, arg_address_taken empty, saved_restored for ESI/EDI,
// flags_read = 0, flags_written from shl/shld/or. Failure leaves *out
// untouched; success leaves *diagnostic untouched. Diagnostics use the shared
// shape and design 03 §5.1 codes.
bool analyze_v2_i64_facts(std::span<const u8> code, guest_ea code_base,
                          guest_ea function_ea, AbiFacts* out,
                          Diagnostic* diagnostic);

// Probe-only V2 memory+shift straight-line leaf facts (a distinct closed
// scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`), exactly one 32-bit EBP-relative stack-argument read at [ebp+8],
// read-only 32-bit [base+disp] and 8-bit `movzx r32, byte ptr [base+disp]`
// guest memory reads, 32-bit GPR mov/movzx/shl/or (shl is `shl r32, imm8`;
// count is masked with 0x1F), and one plain return. Writes are limited to
// EAX/ECX/EDX. There are no branches/calls/memory writes/locals/LEA/
// address-taking/div/FP/SSE/MMX/prefixes/EH and no 05 FramePlan. shl/or flags
// are recorded in flags_written (shl with masked count 0 writes no flags) but
// no accepted instruction reads flags; the return is I32/EAX (EAX must be
// defined at the return).
//
// On success: scope=V2ShiftLeaf, stack_base_model=EbpFrame, frame_unknown=false,
// entry_live_in/exit_writes from actual non-frame GPR reads/writes,
// normal_returns = the single plain ret, stack_arg_reads = the [ebp+8] read,
// arg_address_taken empty, flags_read = 0, flags_written from shl/or. Failure
// leaves *out untouched; success leaves *diagnostic untouched. Diagnostics use
// the shared shape and design 03 §5.1 codes.
bool analyze_v2_shift_facts(std::span<const u8> code, guest_ea code_base,
                            guest_ea function_ea, AbiFacts* out,
                            Diagnostic* diagnostic);

// Probe-only V2 FP leaf facts (a distinct closed scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`), exactly one 32-bit EBP-relative stack-argument slot [ebp+8], 32-bit
// GPR mov/and/or with writes limited to EAX/ECX/EDX, the closed arg-slot write
// `mov [ebp+8],r32` (modeled as a local slot; NOT guest memory), and exactly
// one x87 `fld dword ptr [ebp+arg]` (the only x87 instruction accepted). The
// arg-slot write updates the local slot; later reads of [ebp+8] are recorded
// as EBP-relative stack-arg reads with written_before_read=true (the initial
// read-before-write read is the ABI parameter evidence). There is no general
// guest memory, no other x87 form (fldcw/fenv/fadd/fld st(i)/tbyte), no
// branch/call/CFG, no locals/LEA/address-taking, no div/SSE/MMX, no prefixes
// and no EH. Flags written by and/or are recorded in flags_written but no
// accepted instruction reads flags.
//
// On success: scope=V2FpLeaf, stack_base_model=EbpFrame, frame_unknown=false,
// entry_live_in/exit_writes from actual non-frame GPR reads/writes plus ST0
// (the fld writes ST0), normal_returns = the single plain ret, stack_arg_reads
// = the [ebp+8] reads (one read-before-write plus the fld read after the slot
// write for the target), arg_address_taken empty, flags_read = 0, flags_written
// from and/or. The ABI return is F64/ST0 (the caller performs the host double
// mapping); there is no x87 stack/fenv state. Failure leaves *out untouched;
// success leaves *diagnostic untouched. Diagnostics use the shared shape and
// design 03 §5.1 codes.
bool analyze_v2_fp_facts(std::span<const u8> code, guest_ea code_base,
                         guest_ea function_ea, AbiFacts* out,
                         Diagnostic* diagnostic);

// Probe-only V2 write/zeroing straight-line leaf facts (a distinct closed
// scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`), exactly one 32-bit read-before-write EBP stack-argument read at
// [ebp+8], 32-bit GPR mov r32,r32 / mov r32,imm32, the zeroing idiom xor r,r
// (reads neither operand; writes flags CF/PF/ZF/SF/OF, AF undefined), and
// 32-bit general guest memory writes `mov [base+disp], r32` with a non-frame
// 32-bit base GPR and no index. Writes are limited to EAX/ECX/EDX plus guest
// memory. There are no general guest memory reads, branches/calls/CFG/div/
// locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH and no 05 FramePlan.
// Flags written by xor are recorded in flags_written but no accepted
// instruction reads flags (flags_read == 0). The base GPR and stored value GPR
// are recorded as reads (entry_live_in if read before written).
//
// On success: scope=V2WriteLeaf, stack_base_model=EbpFrame, frame_unknown=false,
// entry_live_in/exit_writes from actual non-frame GPR reads/writes,
// normal_returns = the single plain ret, stack_arg_reads = the [ebp+8] read,
// memory_writes = each store in instruction order (base GPR, u32-normalized
// displacement, 32-bit width, instruction EA), arg_address_taken empty,
// flags_read = 0, flags_written from xor. Failure leaves *out untouched;
// success leaves *diagnostic untouched. Diagnostics use the shared shape and
// design 03 §5.1 codes.
bool analyze_v2_write_facts(std::span<const u8> code, guest_ea code_base,
                            guest_ea function_ea, AbiFacts* out,
                            Diagnostic* diagnostic);

// Probe-only V2 write/read (stdcall copy) straight-line leaf facts (a distinct
// closed scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp; ret`),
// exactly two 32-bit EBP-relative stack-argument reads at [ebp+8]/[ebp+0Ch]
// (both required, no other slot), exactly one read-only 32-bit general guest
// memory read `mov r32,[base+disp]` (non-frame base, no index), exactly one
// 32-bit general guest memory write `mov [base+disp],r32` (non-frame base, no
// index), the zeroing idiom xor r,r, and one `ret imm16` with
// ret_imm_bytes == 8. Writes are limited to EAX/ECX/EDX plus guest memory.
// There are no branches/calls/CFG/div/locals/LEA/address-taking/FP/SSE/MMX/
// prefixes/EH and no 05 FramePlan. Flags written by xor are recorded in
// flags_written but no accepted instruction reads flags (flags_read == 0).
//
// On success: scope=V2WriteReadLeaf, stack_base_model=EbpFrame,
// frame_unknown=false, entry_live_in empty (a GPR read before any write, e.g.
// EBX/ESI/EDI, is rejected by this facts scope), exit_writes from actual
// non-frame GPR writes, normal_returns = the single ret (ret_imm_bytes 8),
// stack_arg_reads = the two EBP slots in first-read order, memory_reads = the
// single read (base GPR, u32-normalized displacement, 32-bit width, instruction
// EA), memory_writes = the single store, arg_address_taken empty, flags_read =
// 0, flags_written from xor. Failure leaves *out untouched; success leaves
// *diagnostic untouched. Diagnostics use the shared shape and design 03 §5.1
// codes. This is a narrow probe-only scope, NOT general 03 S2/S3.
bool analyze_v2_write_read_facts(std::span<const u8> code, guest_ea code_base,
                                 guest_ea function_ea, AbiFacts* out,
                                 Diagnostic* diagnostic);

// Probe-only V2 thiscall straight-line leaf facts (a distinct closed scope).
//
// Accepts the standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret imm16`), exactly two 32-bit EBP-relative stack-argument reads at
// [ebp+8]/[ebp+0Ch] (both required, no other slot), 32-bit GPR mov
// r32,r32/imm32, exactly two 32-bit general guest memory writes
// `mov [base+disp],r32` whose base is ECX (the incoming this pointer), one
// `ret imm16` with ret_imm_bytes == 8, and no general guest memory reads.
// Writes are limited to EAX/ECX/EDX plus guest memory. The only accepted
// entry live-in is ECX: it is the this pointer read before any write (this is
// a real incoming value, not an undefined GPR); any other register read
// before write, including EBX/ESI/EDI, is rejected. There are no branches/
// calls/CFG/div/locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH and no 05
// FramePlan. flags_read and flags_written are 0 (the closed table contains no
// flag reader and no flag-writing instruction).
//
// On success: scope=V2ThisLeaf, stack_base_model=EbpFrame, frame_unknown=false,
// entry_live_in={ECX}, exit_writes from actual non-frame GPR writes,
// normal_returns = the single ret (ret_imm_bytes 8), stack_arg_reads = the two
// EBP slots in first-read order, memory_reads empty, memory_writes = the two
// stores in instruction order (base ECX, u32-normalized displacement, 32-bit
// width, instruction EA), arg_address_taken empty, flags_read = 0. Failure
// leaves *out untouched; success leaves *diagnostic untouched. Diagnostics use
// the shared shape and design 03 §5.1 codes. This is a narrow probe-only
// scope, NOT general 03 S2/S3.
bool analyze_v2_this_facts(std::span<const u8> code, guest_ea code_base,
                           guest_ea function_ea, AbiFacts* out,
                           Diagnostic* diagnostic);

// Probe-only V2 single-ECX frameless CFG facts (a distinct closed scope).
//
// Accepts only a frameless, no-stack body: no EBP frame/prologue and no
// ESP/EBP operands, no stack arguments, no guest memory, no calls/FP/SSE/MMX/
// prefixes/EH and no callee-saved registers. Accepted forms are 32-bit
// EAX/ECX/EDX mov r32,r32 / mov r32,imm32, zeroing xor r,r, test/and/add
// r32,r32/imm, inc r32 (PF/AF/ZF/SF/OF written, CF unchanged),
// shr r32,imm8 (x86 0x1F count mask; a zero masked count leaves
// flags unchanged), direct in-function jmp/jcc for CF/ZF conditions
// B/Ae/E/Ne/Be/A, nop, and ret/ret imm16. ECX is the sole Register ECX
// parameter (entry_live_in == {ECX}) and is a typed value; any other
// read-before-write GPR, including EBX/ESI/EDI, is rejected. The CFG is
// analyzed with must-defined dataflow: jcc conditions must have their CF/ZF
// flags defined on every incoming path, and every ret must be reached with
// EAX defined. Exactly one normal return with ret_imm_bytes == 0 is required.
// This scope is the probe-only single Register ECX parameter equivalence class
// (single-argument fastcall vs zero-stack thiscall is deliberately not
// distinguished; general call-site/method-slot classification is not claimed).
//
// On success: scope=V2FastcallLeaf, stack_base_model=NoStackAccess,
// frame_unknown=false, entry_live_in={ECX}, exit_writes is the union of
// non-frame GPRs written by reachable instructions (may-write clobber set;
// target EAX+ECX+EDX), normal_returns = the single plain ret, stack_arg_reads/
// memory_reads/memory_writes/arg_address_taken/saved_restored empty,
// cfg_blocks/branches recorded, flags_read from jcc (target ZF) and
// flags_written from accepted forms (CF/ZF). Failure leaves *out untouched;
// success leaves *diagnostic untouched. Diagnostics use the shared shape and
// design 03 §5.1 codes. This is a narrow probe-only scope, NOT general 03
// S2/S3.
bool analyze_v2_fastcall_facts(std::span<const u8> code, guest_ea code_base,
                               guest_ea function_ea, AbiFacts* out,
                               Diagnostic* diagnostic);

// Standard C++ EH-frame facts scope (03-M1b, AbiFactsScope::EhFrameCfgFacts).
//
// `code` is the contiguous function hull [function_ea, function_ea+code.size());
// gap bytes inside the hull are never decoded or classified. The caller must
// supply explicit code windows through `inputs` (at least one of
// normal_code_windows / non_normal_ranges; see EhFrameFactsInputs).
//
// The entry must be a standard C++ EH frame prologue (design-03-eh-facts
// §1.2): push ebp; mov ebp,esp; push -1; push handler-imm; mov rA,fs:[0];
// push rA; zero or more interleaved frame-setup operations (sub esp,imm; one
// GS cookie triple mov rB,[abs]; xor rB,ebp; mov [ebp+neg],rB; push
// callee-saved EBX/ESI/EDI saves; temp push rC); lea rD,[ebp+neg]; mov
// fs:[0],rD. A plain EBP frame is rejected (eh_frame_prologue).
//
// Accepted body forms: 8/32-bit value mov, add/sub/and/or/xor/cmp/test/sbb,
// inc, sar/shr imm8, nop, lea r32,[...] with non-ESP base, opaque direct /
// register / memory near calls (recorded in call_sites; conservative
// {EAX,ECX,EDX} clobber, flags undefined), direct jmp/jcc with the shared
// CF/ZF/SF/OF conditions, push/pop of 32-bit GPR or push imm32, sub/add
// esp,imm32, mov [ebp+disp],esp, and general/absolute/EBP-relative 8/32-bit
// memory reads/writes and RMW. FS is allowed only as `fs:[0]` in the prologue
// plus the epilogue/body `mov fs:[0],r` / `mov r,fs:[0]` EH-node forms. A
// normal return path must end with an epilogue that restores every prologue
// save/temp item in LIFO order, then mov esp,ebp; pop ebp; ret/ret imm16.
//
// Facts semantics: exit_writes is the may-write union of explicit non-call
// body GPR writes at normal returns (prologue/GS/node setup writes and opaque
// call clobbers are excluded; saved/restored registers are excluded);
// call_sites carries the call clobber set. return_outputs records the last
// writer (Incoming/PrologueSetup/Explicit/CallResult/Mixed) of all six
// non-frame GPRs at every normal return. stack_arg_reads records only
// 32-bit EBP-relative no-index aligned positive slots; frame_local_aliases
// groups EBP-base LEA facts; arg_address_taken stays empty. entry_live_in is
// the GPR byte read-before-write set (EBP/ESP structural uses and prologue
// save pushes excluded; temp pushes count). Local/flags must-definedness is
// not checked.
//
// On failure *out is completely untouched and (when non-null) *diagnostic is
// filled with an analyze-phase Diagnostic; on success *out is replaced,
// scope == EhFrameCfgFacts, and *diagnostic is untouched.
bool analyze_eh_frame_facts(std::span<const u8> code, guest_ea function_ea,
                            const EhFrameFactsInputs& inputs, AbiFacts* out,
                            Diagnostic* diagnostic);

}  // namespace age::engine::codegen
