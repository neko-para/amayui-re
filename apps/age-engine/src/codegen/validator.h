// Shared whole-function constraints over a built CFG / AbiFacts.
//
// Scope-neutral whole-function checks and NormalReturn collection. The current
// unified analysis path is analyze_function (one decode, CFG, union
// classification and dataflow); validate_instruction over the same union
// classifier is only a compatibility wrapper. There is no scope, ABI-name or
// capability-profile dispatch here. Callers supply structural expectations as
// data; a GuestAbi is accepted only as optional data (for the exit-writes
// check), never as a selector.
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
#include "codegen/cfg.h"
#include "codegen/insn_effects.h"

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

// Public compatibility wrapper: the decoded instruction plus the validated
// union-classifier effects (InsnEffects, insn_effects.h). Existing callers keep
// accessing validated.insn/role/structure/flags/regs/mem.
struct ValidatedInsn : InsnEffects {
    DecodedInsn insn;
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
// S2a direct-call assumption (NOT ABI evidence): for each direct call site in
// `call_sites` (CallTargetKind::Direct), analyze_function treats the call as
// returning I32 in EAX (`CallDirect` defines/writes EAX and clears the tracked
// CFG flags). That is a fixed convention assumption of the direct-call closed
// table, not a fact inferred for the target, so consumers must not read the EAX
// definition as ABI/return evidence. The call-plan resolver and
// generate_function verify the target FunctionEntry ABI (return I32/{EAX},
// width 32, writes == {EAX}, cleanup) before emitting.
//
// F2a call-clobber facts: alongside the unchanged `defined` state (EAX/ECX/EDX
// stay marked defined after a call), the analyzer records a per-byte
// `clobbered` state that a call sets for ECX/EDX (EAX is the modeled return).
// Same-block/CFG-path bytes are cleared only by an explicit write/restore of
// those bytes; a join ORs the clobbered bytes conservatively. The clobbered
// bytes are exposed on each instruction's `gpr_clobbered_before` and on each
// read's `clobbered_mask`; a read whose needed bytes are clobbered never
// contributes to `entry_live_in`. F2a uses these facts only for call-argument
// register sources (a stale ECX after a call cannot be passed as this/Reg);
// ordinary-read rejection and return_defs tightening are F2b. `defined`,
// `return_defs`, `exit_writes`, `return_outputs` and `call_sites` values are
// intentionally unchanged in F2a.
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
    // F2a: bytes this read needed that were clobbered by an earlier call
    // (missing_mask still reflects only the must-defined `defined` state).
    u8 clobbered_mask = 0;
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
    // F2a: per-GPR byte mask of values clobbered by an earlier call before
    // this instruction (path-intersection is not implied: a join ORs bytes).
    std::array<u8, 8> gpr_clobbered_before{};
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
    FlagsMask flags_read = 0;
    FlagsMask flags_written = 0;
    FlagsMask flags_undefined = 0;

    // -----------------------------------------------------------------------
    // R2 S1a canonical facts. Appended after the legacy fields so existing
    // code keeps compiling; the old fields above keep their meaning (in
    // particular exit_writes/return_defs semantics are unchanged in S1a).
    // -----------------------------------------------------------------------
    // Unified canonical call-site vocabulary, populated by analyze_function
    // from direct adjacent-push clusters and opaque register/memory calls.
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

// Canonical instruction compatibility wrapper over the union classifier
// (shared table union the EH-frame facts table; no WinMain-only capability is
// added). It fills the legacy default structural roles for standalone
// callers (push ebp -> PushEbp, callee-saved push -> PushCalleeSaved, other
// push -> PushCallArg, direct call -> CallDirect, add esp,imm -> AddEspImm);
// it is NOT a second acceptance table. Unsupported forms produce
// gen.op_unclassified/gen.form_unsupported/gen.esp_unsupported with form
// gen_instruction. No scope/ABI name/capability profile is consulted. On false
// *out is untouched.
bool validate_instruction(const DecodedInsn& insn, ValidatedInsn* out,
                          Diagnostic* diagnostic, std::string module = {},
                          std::optional<guest_ea> fn_ea = std::nullopt);

// R2 S2a canonical analysis window options. No scope/strict/EA/name field:
// normal_ranges non-empty is authoritative; otherwise the normal windows are
// derived by subtracting non_normal_ranges (the caller's exclusions) from the
// function hull. Windows are validated by the unified analyzer.
struct FunctionAnalysisOptions {
    std::span<const abi::CodeRange> normal_ranges;
    std::span<const EhFactsExclusion> non_normal_ranges;
};

// M3b-1 native frontend report. It is filled only by the single
// analyze_function; callers that do not pass it keep the old behavior. It
// carries frontend-native facts only (no coverage/pass/ledger types).
enum class FrontendStage { Windows, Decode, Classify, Cfg, Structure, Dataflow };

struct FrontendReport {
    guest_ea function_ea = 0;
    bool analyze_ok = false;
    // True once the CFG stage completed. A later structure/dataflow failure
    // can therefore leave cfg_completed true with analyze_ok false.
    bool cfg_completed = false;
    std::optional<FrontendStage> failed_stage;
    // Structured Diagnostic code (never parsed from the reason text).
    std::string failure_code;
    std::optional<guest_ea> failure_ea;
    // Valid only when analyze_ok && cfg_completed; sorted and de-duplicated.
    // Empty on every failure or when no evidence exists.
    std::vector<guest_ea> reachable_insn_eas;
    bool has_reachable_evidence = false;
};

// M3b-1 unique frontend window-normalization helper shared by
// analyze_function and the read-only frontend inventory (M3b-2). It applies
// the same normal-range/exclusion rules as analyze_function and performs no
// decode, classification, CFG, structure or dataflow work. Preconditions:
// non-null *out, function_ea != 0, and at least one of the normal/exclusion
// range lists non-empty. On false *out is untouched and *diagnostic is filled.
// Native neutral types only.
struct FrontendWindowResult {
    std::vector<abi::CodeRange> normal_windows;
    std::vector<EhFactsExclusion> excluded_ranges;
};

bool normalize_frontend_windows(std::span<const u8> code, guest_ea function_ea,
                                const FunctionAnalysisOptions& options,
                                FrontendWindowResult* out,
                                Diagnostic* diagnostic);

// ---------------------------------------------------------------------------
// M3b-2 native read-only frontend inventory (design-03-m3-coverage §3.6/§5.1).
//
// The inventory is a non-fail-fast, read-only scan inside this same frontend
// TU. It reuses the unique window-normalization helper, decode_instruction and
// the same union classifier; it never builds a CFG, runs structure/dataflow,
// ABI inference, call-plan resolution or code generation, and it never
// produces a FunctionAnalysis/ActionProgram. It returns frontend-native
// observations only: TransformedCandidate / PolicyDropCandidate /
// KnownGapCandidate / Unresolved. It does not receive an F1 FrontendReport,
// does not return CfgIr/MachineIr members and does not sign ExplicitDrop,
// KnownGap or Unaccounted (the test-only observer/owner batch does that).
// No coverage/pass/barrier/action types are used here.
// ---------------------------------------------------------------------------
enum class FrontendBarrier { B0, B1 };
enum class FrontendCandidateKind {
    FunctionCandidate,
    CodeCandidate,
    InstructionCandidate,
};
enum class FrontendAssessment {
    TransformedCandidate,  // decode/classify succeeded; not a CFG/IR member
    PolicyDropCandidate,   // named frontend policy evidence candidate
    KnownGapCandidate,     // registered handler gap candidate
    Unresolved,            // raw unknown; owner computes Unaccounted
};
enum class FrontendPolicy {
    WindowExclusion,
    Padding,
    Data,
    Unreachable,
    Alignment,
    EhHandlerOrFunclet,
    Other,
};
enum class FrontendOwner {
    Module01,
    Module02,
    Module03,
    Module06,
    Module12,
    Unknown,
};
enum class FrontendReason {
    Other,
    FrontendReject,
    FrontendCfgFailed,
    FrontendWindowFailed,
    FrontendStructureFailed,
    FrontendDataflowFailed,
    HandlerNotImplemented,
    Padding,
    Data,
    Unreachable,
    Alignment,
    WindowExclusion,
};

// Native frontend policy evidence supplied by the owning slice (F0/F1/01/06).
// An entry is actionable only with a named owner and non-empty detail/proof.
struct FrontendPolicyEvidence {
    FrontendPolicy policy = FrontendPolicy::Other;
    FrontendOwner owner = FrontendOwner::Unknown;
    guest_ea begin = 0;
    guest_ea end = 0;
    std::string detail;
    std::string proof;
};

struct FrontendDiagnostic {
    // Nullopt for an API precondition / empty-input diagnostic (not a real
    // frontend stage; mirrors the F1 FrontendReport::failed_stage rule).
    std::optional<FrontendStage> stage;
    std::string code;
    std::string detail;
    std::optional<guest_ea> ea;
};

// Inventory input: the same hull/window rules as F1. It intentionally has no
// F1 report member; only the observer consumes the F1 report.
struct FrontendInventoryInput {
    guest_ea function_ea = 0;
    std::span<const u8> code;
    FunctionAnalysisOptions windows;
    std::span<const FrontendPolicyEvidence> evidence;
};

struct FrontendCandidateObservation {
    FrontendBarrier barrier = FrontendBarrier::B0;
    FrontendCandidateKind kind = FrontendCandidateKind::FunctionCandidate;
    guest_ea function_ea = 0;
    guest_ea source_ea = 0;
    u16 length = 0;
    u64 ordinal = 0;
    FrontendAssessment assessment = FrontendAssessment::Unresolved;
    FrontendPolicy policy = FrontendPolicy::Other;
    FrontendOwner owner = FrontendOwner::Module03;
    FrontendReason reason = FrontendReason::Other;
    std::string evidence_detail;
    std::string proof;
    std::optional<guest_ea> target_ea;
};

struct FrontendInventoryResult {
    bool ok = false;  // inventory itself completed; not a product success
    std::vector<FrontendCandidateObservation> observations;
    std::vector<FrontendDiagnostic> diagnostics;
};

bool run_frontend_inventory(const FrontendInventoryInput& input,
                            FrontendInventoryResult* out);

// Build the unified CFG and machine facts for `code` starting at function_ea.
// One union classification per instruction (CfgInsn.effects), one dataflow,
// one structure pass (standard EBP / EH / F2a frameless no-stack leaf); no ABI
// is inferred here. On false *out is untouched and *diagnostic filled.
// The additive FrontendReport* is only a read-only diagnostic outlet; the
// old overloads (without the report parameter) keep their exact signatures,
// results, first failure and diagnostics and forward to the single core.
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      const FunctionAnalysisOptions& options,
                      FunctionAnalysis* out, Diagnostic* diagnostic);
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      const FunctionAnalysisOptions& options,
                      FunctionAnalysis* out, Diagnostic* diagnostic,
                      FrontendReport* report);

// Compatibility overload treating the whole code span as one contiguous
// NormalBody range (legacy diagnostics unchanged).
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      FunctionAnalysis* out, Diagnostic* diagnostic);
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      FunctionAnalysis* out, Diagnostic* diagnostic,
                      FrontendReport* report);

// Compatibility overload: only instructions inside `normal_ranges` are
// decoded and classified. Range contract failures are analyze-phase
// gen.layout_mismatch with form gen_function_range and no insn_ea.
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      std::span<const abi::CodeRange> normal_ranges,
                      FunctionAnalysis* out, Diagnostic* diagnostic);
bool analyze_function(std::span<const u8> code, guest_ea function_ea,
                      std::span<const abi::CodeRange> normal_ranges,
                      FunctionAnalysis* out, Diagnostic* diagnostic,
                      FrontendReport* report);

}  // namespace age::engine::codegen
