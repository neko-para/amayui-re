// Shared whole-function constraints over a built CFG / AbiFacts.
//
// P2b slice of the common body layer: this module owns the scope-neutral
// whole-function checks that used to be repeated by the V3 and V2 fastcall
// facts/codegen paths. It also owns NormalReturn collection from a CFG.
//
// There is no scope, ABI-name or capability-profile dispatch here. Callers
// supply structural expectations as data; a GuestAbi is accepted only as
// optional data (for the exit-writes check), never as a selector. The
// instruction closed tables remain the existing classify_* functions (P2b
// does not migrate them).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"
#include "codegen/call_facts.h"
#include "codegen/cfg.h"

namespace age::engine::codegen {

// Collect every normal return (ret / ret imm16) from a built CFG in
// instruction order. tail_jump is false for these in-function returns.
std::vector<NormalReturn> collect_normal_returns(const Cfg& cfg);

struct WholeFunctionConstraints {
    // Exact entry live-in set, when present.
    std::optional<abi::RegSet> entry_live_in;
    // Require that no instruction consumes arithmetic flags.
    bool require_no_flags_read = false;
    // Compare facts.exit_writes with the supplied GuestAbi.writes. The GuestAbi
    // pointer may be null when this and the require_eax check are not used.
    bool require_exit_writes_equal_abi = false;
    bool require_exit_writes_contain_eax = false;
    // Requires abi != nullptr: every stack-arg read must be a 32-bit
    // EBP-relative slot that maps to a declared GuestAbi stack parameter.
    bool require_stack_arg_reads_map_to_abi_params = false;
    bool require_no_stack_arg_reads = false;
    bool require_no_memory_reads = false;
    bool require_no_memory_writes = false;
    // Exact normal-return count and (optionally) ret_imm_bytes == 0 for every
    // normal return.
    std::optional<std::size_t> normal_return_count;
    bool require_plain_returns = false;
};

enum class WholeFunctionViolationKind {
    kNone,
    kEntryLiveIn,
    kFlagsRead,
    kExitWrites,
    kExitWritesRequireEax,
    kStackArgUnmapped,
    kStackArgReadsPresent,
    kMemoryReadsPresent,
    kMemoryWritesPresent,
    kNormalReturnCount,
    kRetImm,
};

struct WholeFunctionViolation {
    WholeFunctionViolationKind kind = WholeFunctionViolationKind::kNone;
    abi::RegSet actual{};
    abi::RegSet expected{};
    u32 flags_read = 0;
    std::size_t normal_return_count = 0;
    guest_ea ret_ea = 0;
    u32 stack_arg_disp = 0;
    u8 stack_arg_width_bits = 0;
};

// Run the enabled constraints in a fixed order: entry live-in, absent flag
// reads, exit writes (exact vs GuestAbi.writes, then required EAX),
// stack-arg-to-ABI mapping, absent stack arguments, absent memory reads,
// absent memory writes, normal-return count, then plain returns. Returns
// false with the first violation; callers map the violation to their legacy
// diagnostic text.
bool validate_whole_function(const AbiFacts& facts, const abi::GuestAbi* abi,
                             const WholeFunctionConstraints& constraints,
                             WholeFunctionViolation* violation);

// Expected shape of one GuestAbi parameter (data only).
struct GuestParamShape {
    abi::AbiClass cls = abi::AbiClass::I32;
    u32 size = 4;
    bool is_this = false;
    abi::Location loc;
};

// Structural expectations for a FunctionEntry's GuestAbi. Again these are data
// expectations, not a scope/ABI name: the same validator serves any caller
// that can state the expected interface shape.
struct AbiShapeConstraints {
    bool require_direct_arg_area = true;
    // False reproduces a legacy caller contract that did not check this
    // metadata.
    bool check_this = true;
    bool this_unused = false;
    bool allow_this_loc_none = true;
    std::optional<abi::Location> allowed_this_loc;
    std::size_t params_count = 0;
    std::vector<GuestParamShape> params;
    // When either bound is set, the parameter count may be any value in the
    // range instead of matching params_count exactly. Parameter shapes are
    // still checked against params[i].
    std::optional<std::size_t> min_params_count;
    std::optional<std::size_t> max_params_count;
    bool check_ret = true;
    abi::RetKind ret_kind = abi::RetKind::I32;
    abi::AbiClass ret_value_cls = abi::AbiClass::I32;
    abi::RegSet ret_regs{};
    u8 ret_width_bits = 32;
    bool check_cleanup = true;
    abi::CleanupOwner cleanup_owner = abi::CleanupOwner::Caller;
    u16 cleanup_ret_imm_bytes = 0;
    bool check_cleanup_unique_or_count = true;
    bool cleanup_unique_ret = true;
    std::size_t cleanup_normal_ret_count = 0;
    // When true, any cleanup mismatch is reported as kCleanupCombined (the
    // caller had one combined condition). Otherwise owner/ret_imm and
    // unique_ret/normal_ret_count are reported separately.
    bool combined_cleanup_check = false;
};

enum class AbiShapeViolationKind {
    kNone,
    kUnknownAbiId,
    kAbiIdMismatch,
    kArgAreaMode,
    kThis,
    kParamCount,
    kParam,
    kRetKind,
    kRetValueClass,
    kRetRegs,
    kRetWidth,
    kCleanupCombined,
    kCleanupOwnerOrRetImm,
    kCleanupUniqueOrCount,
};

struct AbiShapeViolation {
    AbiShapeViolationKind kind = AbiShapeViolationKind::kNone;
    abi::ArgAreaMode arg_area_mode = abi::ArgAreaMode::Direct;
    abi::RetKind ret_kind = abi::RetKind::Void;
    abi::AbiClass ret_value_cls = abi::AbiClass::Unknown;
    abi::RegSet ret_regs{};
    u8 ret_width_bits = 0;
    std::size_t param_index = 0;
};

// Validate the GuestAbi data in `entry` against `constraints`. Checks the ABI
// identity/id, arg-area mode, this loc/unused, parameter count/shape, return
// shape and cleanup metadata in that order. Callers map the violation kind to
// their legacy diagnostic text; this module has no scope/ABI-name strings.
bool validate_abi_shape(const abi::FunctionEntry& entry,
                        const AbiShapeConstraints& constraints,
                        AbiShapeViolation* violation);

// ---------------------------------------------------------------------------
// P5 shared function semantics (design 03 §2.3.1-§2.3.2).
//
// These types/APIs are the scope-neutral body layer used by the generic CFG
// path. They are not a new scope or capability profile: validate_instruction
// is one closed table over decoded forms, and analyze_function builds the
// shared Cfg plus machine facts. No EA/name/bytes/ABI-name selector is an
// input; ABI inference consumes the resulting interface evidence separately.
// ---------------------------------------------------------------------------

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

enum class ValidatedMemKind : u8 { StackArg, StackLocal, General };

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
};

struct ValidatedInsn {
    DecodedInsn insn;
    InsnRole role = InsnRole::Abort;
    StructuralKind structure = StructuralKind::None;
    FlagsFacts flags;
    std::vector<ValidatedRegEffect> regs;
    std::optional<ValidatedMemAccess> mem;
};

// One EBP-relative host-local slot fact (negative displacement from EBP).
// Locals are host locals until the 05 FramePlan exists; nothing here makes a
// guest stack access.
struct LocalSlotFact {
    std::int32_t ebp_disp = 0;
    u8 width_bits = 32;
};

// Shared machine facts produced by analyze_function. ABI inference consumes
// only the interface subset (entry_live_in, stack_arg_reads, saved_restored,
// normal_returns, exit_writes, arg_address_taken); locals/memory/flags/CFG are
// body facts and do not select an ABI.
//
// S2a direct-call assumption (NOT ABI evidence): when `direct_calls` is
// non-empty, analyze_function treats each direct call as returning I32 in EAX
// (`CallDirect` defines/writes EAX and clears the tracked CFG flags). That is a
// fixed convention assumption of the 03-S2a closed table, not a fact inferred
// for the target, so consumers must not read the EAX definition as ABI/return
// evidence. The S2a-2 generator verifies the target FunctionEntry ABI (return
// I32/{EAX}, width 32, writes == {EAX}, cleanup) before emitting. 02 does not
// simulate caller-saved-register clobber: local SSA values stay live across a
// call and other GPRs' defined/written state is deliberately left unchanged;
// `writes == {EAX}` is the generator's conservative closed-table check that
// forbids hidden output (e.g. ECX/EDX results), not something needed to keep
// the caller's registers intact.
//
// R2 S1b per-instruction definedness facts. The shared analyzer records these
// in its single dataflow (a deterministic replay from the converged block
// in-states) instead of rejecting undefined flags/locals/post-restore uses;
// the shared generation validation entry consumes them. `*_before` /
// `defined_before_mask` are must-defined (path-intersection) values. A read's
// `missing_mask` is the byte mask the read needed but was not defined; the
// validation layer decides whether an entry live-in (API register parameter)
// makes a missing GPR byte legitimate. Facts are never projected into AbiFacts.
struct GprReadDefinednessFact {
    abi::Reg reg = abi::Reg::NONE;
    u8 width_bits = 0;
    u8 byte_offset = 0;
    u8 missing_mask = 0;
};

// A read or write of a callee-saved GPR after its `pop` restore. The shared
// analyzer used to reject these directly; the generation validation entry now
// rejects them (GprReadAfterRestore / GprWriteAfterRestore).
struct GprUseAfterRestoreFact {
    abi::Reg reg = abi::Reg::NONE;
    bool write = false;
    u8 byte_offset = 0;
    u8 width_bits = 0;
};

// One EBP-relative host-local access. `ebp_disp` is relative to EBP (negative
// local slots in the current shared table); `defined_before_mask` is the
// byte mask defined on all incoming paths before the access; `missing_mask`
// is the needed-but-missing byte mask for a read (0 for a pure write).
struct LocalAccessDefinednessFact {
    std::int32_t ebp_disp = 0;
    u8 width_bits = 0;
    bool read = false;
    bool write = false;
    u8 defined_before_mask = 0;
    u8 missing_mask = 0;
};

// One fact per CFG instruction, in instruction order. `gpr_defined_before` is
// indexed by Gpr32 (EAX..EDI); `flags_defined_before`/`flags_missing` use the
// tracked CF/ZF/SF/OF mask. `after_restore_uses` is the old "pop then read or
// write callee-saved" fact. Neither missing flags/locals nor post-restore uses
// fail analyze_function; they are facts for generation validation.
struct InsnDefinednessFact {
    guest_ea ea = 0;
    std::array<u8, 8> gpr_defined_before{};
    FlagsMask flags_defined_before = 0;
    std::vector<GprReadDefinednessFact> gpr_reads;
    FlagsMask flags_read = 0;
    FlagsMask flags_missing = 0;
    std::vector<LocalAccessDefinednessFact> local_accesses;
    std::vector<GprUseAfterRestoreFact> after_restore_uses;
};

struct FunctionFacts {
    StackBaseModel stack_base_model = StackBaseModel::Unknown;
    bool frame_unknown = true;
    abi::RegSet entry_live_in;
    abi::RegSet exit_writes;
    // Registers written on every normal return path (intersection). This is
    // body return-definition evidence; ABI inference decides the return
    // contract separately, so this is not used as an ABI selector here.
    abi::RegSet return_defs;
    std::vector<StackArgRead> stack_arg_reads;
    std::vector<LocalSlotFact> local_slots;
    std::vector<MemoryRead> memory_reads;
    std::vector<MemoryWrite> memory_writes;
    std::vector<SavedRestored> saved_restored;
    std::vector<NormalReturn> normal_returns;
    std::vector<BranchFact> branches;
    std::vector<CfgBlockFact> cfg_blocks;
    std::vector<guest_ea> arg_address_taken;
    // 03-S2a direct-call clusters (populated from the adjacent push/call/add
    // esp cluster). Each entry is a 03-internal provisional fact, not a 02
    // CallSiteAbi and not ABI evidence. Non-empty means the EAX definitions and
    // cleared flags above include the fixed I32/EAX call-result assumption
    // documented on FunctionFacts; a consumer that does not verify the target
    // ABI must not rely on those call results.
    std::vector<DirectCallFact> direct_calls;
    FlagsMask flags_read = 0;
    FlagsMask flags_written = 0;
    FlagsMask flags_undefined = 0;

    // -----------------------------------------------------------------------
    // R2 S1a canonical facts. Appended after the legacy fields so existing
    // code keeps compiling; the old fields above keep their meaning (in
    // particular exit_writes/return_defs semantics are unchanged in S1a).
    // -----------------------------------------------------------------------
    // Unified call-site vocabulary. The shared S1a analyzer still records only
    // the legacy direct_calls cluster facts and leaves this empty; direct_calls
    // must not be read as this canonical field.
    std::vector<CallSiteFact> call_sites;
    std::vector<FrameLocalAlias> frame_local_aliases;
    std::vector<ReturnOutputFact> return_outputs;
    EhRegionFacts eh_region;
    // Canonical EBP-relative frame access facts (fixed shared accesses in S1a;
    // index/dynamic forms are recorded as DynamicUnresolved/fail_closed by the
    // analyzer when they are accepted in a later slice, never folded away).
    std::vector<FrameAccessFact> frame_accesses;
    std::vector<LeaFact> lea_facts;
    std::vector<SegmentAccessFact> segment_accesses;
    // Non-frame GPRs written by frame/EH/GS/node setup (not body writes).
    // Used only by the generation-side codegen_writes derivation; not ABI
    // evidence. The shared S1a standard EBP frame has no such non-frame setup
    // writes, so it stays empty.
    abi::RegSet prologue_setup_writes;
    // R2 S1b per-instruction definedness facts, one per CFG instruction in
    // instruction order. Analysis records these and no longer rejects missing
    // flags/locals or post-restore uses; generation validation consumes them.
    std::vector<InsnDefinednessFact> insn_definedness;
};

struct FunctionAnalysis {
    Cfg cfg;
    std::vector<ValidatedInsn> insns;
    FunctionFacts facts;
    // R2 S1a identity/windows (H2). On success function_ea is the analyzed
    // entry and normal_ranges is the actual decoded normal window; on failure
    // *out is untouched. excluded_ranges is the normalized exclusion window
    // (empty for the shared analyzer, which has no exclusion input).
    guest_ea function_ea = 0;
    std::vector<abi::CodeRange> normal_ranges;
    std::vector<EhFactsExclusion> excluded_ranges;
};

// Shared instruction closed table over the decoded IR. Accepts the forms the
// shared CFG emitter implements: standard EBP frame structure, callee-saved
// EBX/ESI/EDI push/pop, 32-bit value ops, 8-bit mov and cmp/test, EBP-relative
// locals and stack-argument reads, general read-only memory including indexed
// addressing, CF/ZF/SF/OF flag facts, direct branches and multi-return. S2a
// also accepts the call-cluster markers PushCallArg (push EAX/ECX/EDX or a
// 32-bit non-relative immediate), CallDirect (direct rel32 call) and AddEspImm
// (add esp,32-bit immediate); the function-level cluster rule lives in
// analyze_function. Unsupported forms produce gen.op_unclassified/
// gen.form_unsupported. No scope/ABI name/capability profile is consulted. On
// false *out is untouched.
bool validate_instruction(const DecodedInsn& insn, ValidatedInsn* out,
                          Diagnostic* diagnostic, std::string module = {},
                          std::optional<guest_ea> fn_ea = std::nullopt);

// Build the shared CFG and machine facts for `code` starting at function_ea.
// No ABI is inferred here. S2a direct-call clusters are validated across the
// function (adjacent push arguments in the same block, immediate cleanup
// add esp) and recorded in facts.direct_calls; their CallDirect EAX definition
// is the fixed I32/EAX assumption documented on FunctionFacts. On false *out
// is untouched and *diagnostic filled.
//
// This legacy overload treats the whole code span as one contiguous NormalBody
// range; its behavior and diagnostics are unchanged.
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      FunctionAnalysis* out, Diagnostic* diagnostic);

// Same analysis, but only instructions inside `normal_ranges` are decoded and
// classified. `code` is the contiguous hull [function_ea, function_ea +
// code.size()) covering every range; bytes between ranges are gap bytes and
// are never decoded, classified, emitted or counted as normal returns. Range
// contract failures (and all other failures) are analyze-phase diagnostics;
// a range contract failure is gen.layout_mismatch with form
// gen_function_range and no insn_ea.
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      std::span<const abi::CodeRange> normal_ranges,
                      FunctionAnalysis* out, Diagnostic* diagnostic);

}  // namespace age::engine::codegen
