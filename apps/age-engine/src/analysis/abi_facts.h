// Module 03: canonical AbiFacts (machine facts) and the 02 projection DTO.
//
// This header is data only. analyze_function produces canonical FunctionFacts
// and abi_facts_from_analysis projects them into AbiFacts; the former
// probe-only V1/V2/V3 analyzers and closed scopes were removed in R4b-1a.
//
// IMPORTANT: this is NOT a complete S1 AbiFacts. Design 03/02 fields that are
// deliberately NOT present (and must not be treated as "none"/empty facts)
// include:
//   tail_targets, byval_copy_shape, flags_cross_call, address_taken,
//   function_pointer_uses. The appended call_sites, frame_local_aliases,
//   return_outputs, eh_region and stack_slot_uses facts are filled by the
//   unified projection; consumers must treat absent facts as
//   unanalyzed/unknown, never as evidence of absence. In particular,
//   stack_slot_uses being empty may mean "no StackArg read" or "not analyzed";
//   only stack_slot_analysis_unknown == false makes it absence evidence.
//   stack_slot_analysis_unknown is a diagnostic/shape marker, not a shared ABI
//   policy gate.
//   exit_writes is not a substitute for the full per-return return-output/
//   definition-source facts of a complete S1 AbiFacts.
#pragma once

#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "analysis/ir.h"

namespace age::engine::codegen {

// Provenance of the facts. A default-constructed AbiFacts is Unanalyzed;
// the unified projection sets UnifiedFunction.
enum class AbiFactsScope : u8 {
    Unanalyzed = 0,
    // Projection provenance only: the canonical FunctionFacts produced by the
    // unified analyze_function path (standard EBP, EH, frameless no-stack
    // leaves and restricted frameless frames alike) and projected by
    // abi_facts_from_analysis. Consumers use generic 02 inference and do not
    // dispatch on scope.
    UnifiedFunction,
};

// Frame model facts emitted by the unified analyzer/projection. EBP/ESP/FPO/
// fuzzy-sp/EH-prologue models beyond these are not invented here.
enum class StackBaseModel : u8 {
    // Proven no-frame model (F2a frameless no-stack leaf or the restricted
    // frameless frame): the unified structure pass proved there is no EBP/ESP
    // frame, no EBP/ESP value use, no local/frame stack memory, no fs:[0], no
    // sub esp, no leave/mov esp,ebp, and no EBP-relative LEA. A no-stack leaf
    // has no push/pop/sub/add esp/call/LEA; the restricted frameless frame may
    // additionally save/restore callee-saved registers, make calls with
    // call-adjacent add esp cleanup, form general LEAs and perform general
    // 8/32-bit memory reads (and conservative 32-bit no-index stores). This is
    // a known no-frame model (frame_unknown=false), not an unknown frame.
    NoStackAccess = 0,
    // A structural frame form was seen but no frame model was analyzed
    // (frame_unknown=true); not a claim of "no stack access".
    Unknown,
    // Standard EBP / EH frame analyzed; stack-argument reads are EBP-relative.
    // No 05 FramePlan, no locals/alloca, and no general guest memory.
    EbpFrame,
};

// One normal return site (near ret / ret imm16); tail_jump records a
// tail-jump return.
struct NormalReturn {
    guest_ea ea = 0;
    u16 ret_imm_bytes = 0;
    bool tail_jump = false;

    friend bool operator==(const NormalReturn&, const NormalReturn&) = default;
};

// A stack-argument read fact. `address` is a concrete guest EA when known
// (else 0); for EBP-relative slots `ebp_relative` + positive `ebp_disp`
// encode [ebp+disp] (e.g. [ebp+8] -> 8) and `address` stays 0 when no
// concrete guest EA exists.
struct StackArgRead {
    guest_ea address = 0;
    u8 width_bits = 0;
    // Diagnostic/shape fact: some may-reaching definition before the read is
    // a write (an explicit argument-slot assignment, call may-write, ...).
    // Writes are parameter assignment and this fact is not an ABI policy gate;
    // the read still becomes a stack parameter.
    bool written_before_read = false;
    bool byval_copy = false;
    bool object_field = false;
    // EBP-relative slot identity: address == EBP + ebp_disp, disp >= 8 and
    // 4-byte aligned.
    bool ebp_relative = false;
    u32 ebp_disp = 0;

    friend bool operator==(const StackArgRead&, const StackArgRead&) = default;
};

// May-reaching definition source for one byte of an EBP argument-area 4-byte
// slot ([ebp+8+4k]). CallerEntry is the synthetic entry definition (ea 0);
// ExplicitWrite is an exact fixed-EBP store (ea = write instruction);
// CallMayWrite / MemoryMayWrite are conservative may-definitions from an
// opaque call or a non-fixed-EBP store (ea = instruction); Unknown is the
// unenumerable/dynamic top (ea 0).
enum class SlotDefinitionSource : u8 {
    CallerEntry = 0,
    ExplicitWrite,
    CallMayWrite,
    MemoryMayWrite,
    Unknown,
};

struct SlotDefinitionFact {
    SlotDefinitionSource source = SlotDefinitionSource::CallerEntry;
    guest_ea ea = 0;

    friend bool operator==(const SlotDefinitionFact&,
                           const SlotDefinitionFact&) = default;
};

// One StackArg stack-slot read fact from the EBP argument-area may-reaching-
// definitions analysis. `ebp_disp` is always the 4-byte slot base
// ([ebp+8+4k]); `width_bits` is the actual read width (8/32). `reaching` is the
// union of the reaching-definition sets of all four bytes of that slot at the
// read point, deduplicated and sorted by (ea, source). `unknown` is true when
// `reaching` contains Unknown or the read could not be enumerated. The read of
// a call's own target memory is evaluated before that call's CallMayWrite.
struct StackSlotUseFact {
    guest_ea read_ea = 0;
    std::int32_t ebp_disp = 0;
    u8 width_bits = 32;
    std::vector<SlotDefinitionFact> reaching;
    bool unknown = false;

    friend bool operator==(const StackSlotUseFact&,
                           const StackSlotUseFact&) = default;
};

// A general guest memory write fact (`mov [base+disp], r32`). `base` is a
// non-frame 32-bit GPR read by the instruction (not an immediate concrete EA);
// `disp` is the signed 32-bit displacement normalized as a u32 (negative
// displacements wrap, matching 32-bit EA arithmetic). `width_bits` is the
// store width and `ea` is the instruction EA.
struct MemoryWrite {
    guest_ea ea = 0;       // instruction EA
    abi::Reg base = abi::Reg::NONE;
    u32 disp = 0;
    u8 width_bits = 0;
    // Index addressing facts: false/NONE/1 for fixed [base+disp] accesses.
    // When true, the effective address is base + index*scale + disp with
    // u32-wrapping arithmetic.
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;

    friend bool operator==(const MemoryWrite&, const MemoryWrite&) = default;
};

// A general guest memory read fact (`mov r32,[base+disp]`). `base` is a
// non-frame 32-bit GPR, `disp` is the signed 32-bit displacement normalized as
// a u32, `width_bits` is the read width, and `ea` is the instruction EA.
struct MemoryRead {
    guest_ea ea = 0;       // instruction EA
    abi::Reg base = abi::Reg::NONE;
    u32 disp = 0;
    u8 width_bits = 0;
    // Index addressing facts: false/NONE/1 for fixed [base+disp] accesses.
    // When true, the effective address is base + index*scale + disp with
    // u32-wrapping arithmetic.
    bool has_index = false;
    abi::Reg index = abi::Reg::NONE;
    u8 scale = 1;

    friend bool operator==(const MemoryRead&, const MemoryRead&) = default;
};

// A callee-saved guest register saved by `push` and restored by `pop` on
// normal paths. Such registers are NOT listed in exit_writes.
struct SavedRestored {
    abi::Reg reg = abi::Reg::NONE;
    guest_ea save_ea = 0;
    std::vector<guest_ea> restore_eas;

    friend bool operator==(const SavedRestored&, const SavedRestored&) = default;
};

// One CFG basic block. begin/end are guest EAs (half-open); successors are
// the EAs of successor block begins (all inside the function).
struct CfgBlockFact {
    guest_ea begin = 0;
    guest_ea end = 0;
    std::vector<guest_ea> successors;

    friend bool operator==(const CfgBlockFact&, const CfgBlockFact&) = default;
};

// One direct control-transfer instruction. conditional=false for a direct jmp;
// cond is Cond::None for an unconditional branch.
struct BranchFact {
    guest_ea ea = 0;
    guest_ea target = 0;
    bool conditional = false;
    Cond condition = Cond::None;

    friend bool operator==(const BranchFact&, const BranchFact&) = default;
};

// ---------------------------------------------------------------------------
// Appended canonical fact types (03 unified analysis / AbiFacts projection).
// ---------------------------------------------------------------------------

// Target form of one opaque call site. No target bytes are read and no target
// ABI/call semantics are inferred here.
enum class CallTargetKind : u8 { Direct = 0, Register, Memory };

// One analyzer-observed candidate call argument slot (03 R2 canonical
// call_sites schema). `kind` is the existing push-cluster source vocabulary;
// later slices may append kinds without changing the existing values.
// `source_ea` is the push instruction EA, `width_bits` is the guest stack-slot
// width, and `stack_off` is relative to the observed cluster's top slot (the
// last push is 0); `args` is in guest stack order. This is a candidate, not
// the final attribution: the resolver may defer a push to a later call in the
// same block and P4 claims the plan's `push_ea`.
struct CallArgFact {
    enum class Kind : u8 { Gpr, Imm32, StackArg };
    Kind kind = Kind::Gpr;
    Gpr32 gpr = Gpr32::Eax;
    u32 imm = 0;
    // Valid when kind == StackArg: the EBP-relative read displacement
    // (32-bit [ebp+disp], disp >= 8, 4-byte aligned).
    std::int32_t stack_disp = 0;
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
// `target_reg_abs_source` carries the in-block absolute-load provenance of a
// Register call target (T1b); 0 means provenance was not proven.
//
// R2 S1a appends the unified call-site fields consumed by the R3 resolver:
// args is the analyzer's candidate push cluster in guest stack order
// (direct/register/memory sites share the adjacent body-push cluster rule; a
// Direct call may collect across an immediately preceding ECX setup and a
// Register call across an immediately preceding `mov reg,imm32` or
// `mov reg,dword ptr [abs32]` target setup, with the setup kept as an ordinary
// node). Candidate `args` is not the final attribution: the resolver also
// consumes canonical `analysis.cfg` / `analysis.insns` to order calls in each
// block and may defer a candidate push to a later call's CallEmitPlan. The
// remaining fields are immediate cleanup after the call, the fallthrough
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
    // T1b register-call provenance: when the last in-block write to the
    // target register is `mov reg, dword ptr [abs32]`, this is that absolute
    // EA (0 when no such in-block provenance was proven).
    guest_ea target_reg_abs_source = 0;
    abi::RegSet caller_saved_writes;

    std::vector<CallArgFact> args;
    // True only for a Direct call whose adjacent push cluster was collected
    // across a single immediately preceding 32-bit ECX setup (`mov ecx, r32`,
    // `mov ecx, [mem32]` or `lea ecx, [mem]`; the setup is kept as an ordinary
    // instruction). The resolver uses this to require a thiscall (index-0 Reg
    // ECX) target shape and to reject import/platform resolutions that have no
    // target ABI to check.
    bool args_across_ecx_setup = false;
    // True only for a Direct call whose adjacent push cluster was collected
    // across one or more immediately preceding pure argument value-computation
    // instructions (the computations are kept as ordinary nodes). Unlike
    // args_across_ecx_setup this makes no thiscall/ABI assumption: the clobber
    // check only guarantees each pushed register still holds its call-time
    // value.
    bool args_across_value_computation = false;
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
// These are the single canonical declarations for 03 facts. The 05 thread/
// frame runtime and its bridge were removed with the legacy pipeline; these
// facts remain analysis/ABI evidence only.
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

struct AbiFacts {
    AbiFactsScope scope = AbiFactsScope::Unanalyzed;

    // GPRs read before any write on normal paths. EBP/ESP structural uses are
    // excluded. Uses module 02's Reg/RegSet vocabulary.
    abi::RegSet entry_live_in;

    // GPRs written on the path to ret (the defined-at-ret set). Records every
    // non-ESP/EBP GPR the function writes (EBX/ESI/EDI included); EBP/ESP
    // structural uses and saved/restored registers are excluded.
    abi::RegSet exit_writes;

    // Normal return sites (near ret / ret imm16).
    std::vector<NormalReturn> normal_returns;

    // Frame model facts from the unified analyzer/projection; default
    // Unknown/true until analyzed.
    StackBaseModel stack_base_model = StackBaseModel::Unknown;
    bool frame_unknown = true;

    // EBP-relative stack-argument reads.
    std::vector<StackArgRead> stack_arg_reads;
    // General guest memory writes in instruction order.
    std::vector<MemoryWrite> memory_writes;
    // General guest memory reads in instruction order.
    std::vector<MemoryRead> memory_reads;
    // Address-taken stack arguments/arg area.
    std::vector<guest_ea> arg_address_taken;

    // Callee-saved save/restore facts, CFG blocks, and direct branches.
    std::vector<SavedRestored> saved_restored;
    std::vector<CfgBlockFact> cfg_blocks;
    std::vector<BranchFact> branches;
    // Flags consumed and defined by analyzed instructions.
    FlagsMask flags_read = 0;
    FlagsMask flags_written = 0;

    // Appended canonical facts filled by the unified projection (empty/default
    // when not analyzed, not evidence of absence).
    std::vector<CallSiteFact> call_sites;
    std::vector<FrameLocalAlias> frame_local_aliases;
    std::vector<ReturnOutputFact> return_outputs;
    EhRegionFacts eh_region;
    // Per StackArg read may-reaching definitions in the EBP argument area.
    // Sorted by read_ea; `reaching` is the whole 4-byte slot union at the read
    // point, deduplicated and sorted by (ea, source).
    std::vector<StackSlotUseFact> stack_slot_uses;
    // Diagnostic/shape marker, not a shared ABI policy gate. True unless the
    // unified analysis proved that no stack-slot access could be
    // unknown/unenumerable; default true so an unanalyzed AbiFacts never
    // claims the evidence is complete. Consumers use it to mark skeletons and
    // manifests, not to reject an ABI.
    bool stack_slot_analysis_unknown = true;
};

}  // namespace age::engine::codegen
