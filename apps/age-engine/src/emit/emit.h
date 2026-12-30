// Body C++ emitter — public API (direct-translation form).
//
// Input: one decoded function body (hull bytes + normal ranges + BodyAbiFacts
// + BodyAbiResolution). Output: a compilable C++ function definition that
// translates guest instructions directly onto C++ locals named after the guest
// registers (eax/ecx/edx/ebx/esi/edi). There is no guest register file, no
// flags variable (cf/zf/sf/of/pf/af are NOT stored; a consumer scans backward
// through the same function's linear fallthrough order, skipping flag-pure
// instructions and taking each needed bit from its nearest writer; labels,
// branch targets and non-fallthrough boundaries block), no EFLAGS variable, no
// value-renaming/phi reconstruction and no trampoline/FFI. Unsupported local
// points become explicit MANUAL spots
// (with a `// MANUAL @<spot_ea>` marker in the emitted function text);
// structurally unsupported whole functions become a WHOLE_MANUAL placeholder.
// Nothing is silently skipped.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "analysis/switch_facts.h"

namespace age::engine::codegen::emit {

enum class EmitStatus : u8 {
    EmittedAuto = 0,
    EmittedLocalManual,
    // Body is provided by a hand-written host C++ function
    // (abi/host-overrides.tsv). No body is emitted, but the ABI prototype and
    // dispatch table entry are still generated.
    HostOverride,
    ManualFunction,
    // The EA is a compiler artifact/fragment listed in abi/eh-runtime.tsv as
    // `not_generated`: no body, prototype, dispatch entry or part definition
    // is generated for it.
    NotGenerated,
};

const char* emit_status_name(EmitStatus status) noexcept;

// Manual reasons (local spots; whole-function reasons are in
// EmitResult::whole_reason).
enum class Reason : u8 {
    OpUnsupported = 0,
    FormUnsupported,
    FpOrVector,
    StringOp,
    AtomicOp,
    SegmentOverride,
    FlagPrevNoProduce,
    FlagPrevNotAdjacent,
    FlagLabelBetween,
    IndirectCall,
    IndirectJump,
    UnknownTarget,
    CalleeAbiUnsupported,
    CallArgsMismatch,
    ArgAddressTaken,
    FrameIndexed,
    FrameSlotUnknown,
    EspRelative,
    CallArgMissing,
    CallArgsUnconsumed,
    PushSurplus,
    PushCrossBlock,
    PopWithoutPush,
    ShiftVariable,
    DecodeFailed,
    CfgFailed,
    UnsupportedControlFlow,
    ImportThunkBody,
    AbiUnsupported,
    FrameModified,
    FrameRegisterRead,
    // S2c indirect calls (appended; existing values unchanged).
    // Signature ambiguity: join/block-head, entry-inherited ECX/EDX, save-like
    // pending, same-slot signature conflict.
    IndirectSignatureAmbiguous,
    // Signature unsupported: push width != 32 or more than 16 stack args.
    IndirectSignatureUnsupported,
    // Target register inherited from entry (call r32 with no same-block write).
    IndirectTargetAmbiguous,
    // Target form/read plan cannot produce a value.
    IndirectTargetUnsupported,
    // S2c-r2 (appended): target resolved but its ABI is unreliable/unavailable.
    IndirectTargetAbiUnavailable,
    // S2c-r2 (appended): target ABI usable but the call-site arguments do not
    // match (stack count/pending loss/push width/required registers).
    IndirectTargetArgsMismatch,
};

// Stable lowercase name written to manifest/manual TSVs.
const char* reason_name(Reason reason) noexcept;

struct ManualSpot {
    guest_ea ea = 0;
    u8 length = 0;
    std::string mnemonic;
    Reason reason = Reason::OpUnsupported;
    // Machine-readable detail (append-only text; never parsed for an EA).
    std::string detail;
    // Census columns: op code class and normalized operand form.
    std::string op_class;
    std::string form;
    // placeholder | manual_branch_not_taken | call_skipped | manual_call_args.
    std::string action = "placeholder";
};

struct ImportUse {
    guest_ea slot_ea = 0;
    u8 arity = 0;
    // Win32 shim manifest identity. When shim_name is non-empty the support
    // header declares shim_<shim_name> instead of the legacy
    // shim_<slot8hex> stub. arity is the number of fixed parameters (for a
    // cdecl-varargs shim: the fixed parameter prefix count).
    std::string shim_name;
    bool is_cdecl_varargs = false;
};

// A direct call / tail jump that the typed-call gate refused: the call site
// itself is a manual spot (action call_skipped) and this record is written to
// incompatible.tsv.
struct IncompatibleCall {
    guest_ea site_ea = 0;
    guest_ea target_ea = 0;
    bool tail = false;
    std::string mnemonic;
    std::string form;
    Reason reason = Reason::CalleeAbiUnsupported;
    std::string detail;
    // S2c: an indirect call site (kind=indirect_call in incompatible.tsv).
    bool indirect = false;
};

// S2c indirect-call override (compile-time, per call site). A missing entry
// leaves the site to the default inference. `stack_args` is the number of
// 4-byte stack parameters (top of the pending push stack); any extra pending
// pushes are retained.
struct IndirectOverride {
    guest_ea call_ea = 0;
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    u8 stack_args = 0;
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    abi::CleanupOwner cleanup = abi::CleanupOwner::Unknown;
    std::string note;
};

enum class IndirectStatus : u8 {
    AutoInferred = 0,
    AutoOverride,
    ManualAmbiguous,
    ManualUnsupported,
};

const char* indirect_status_name(IndirectStatus status) noexcept;

// S2c-r2: import signature contract state (frozen TSV -> EmitTargetIndex).
enum class ImportContractState : u8 {
    Usable = 0,
    VarArgs,
    NonStdcall,
    NoPrototype,
    ParseError,
    WideOrAggregate,
    TooManyArgs,
    LabelMismatch,
    NotProvided,
};

// S2c-r2: finite target-resolution outcome for an indirect call site.
enum class TargetResolution : u8 {
    NotAttempted = 0,
    Unresolved,
    MultipleCandidates,
    Import,
    GroupFunction,
    CodeOutsideGroups,
};

// S2c-r2: where the emitted/candidate signature came from.
enum class TargetAbiSource : u8 {
    None = 0,
    GroupAbi,
    ImportContract,
    CallSiteInfer,
    Override,
};

struct EmitImportContract {
    guest_ea slot_ea = 0;
    std::string dll;
    bool by_ordinal = false;
    u16 ordinal = 0;
    std::string name;  // name import; empty for by-ordinal imports
    ImportContractState state = ImportContractState::NotProvided;
    u8 stack_slots = 0;  // valid when state == Usable, 0..16
    std::string detail;  // audit text (unavailable reason token)
    // Win32 shim manifest identity (shim/generated/manifest.tsv). Empty keeps
    // the S2c fallback: slot-named shim stub or rt::resolve_fn<Fn> call.
    std::string shim_name;
    // cdecl-varargs shim (wsprintfA): stack_slots is the fixed parameter
    // prefix count and a call forwards every pending 32-bit stack argument.
    bool is_cdecl_varargs = false;
};

struct EmitAbsSlot {
    guest_ea ea = 0;
    u32 value = 0;
};

struct EmitCodeRange {
    guest_ea begin = 0;
    guest_ea end = 0;
};

// S2c-r2 target-resolution inputs (all ASCII-EA sorted as documented).
struct EmitTargetIndex {
    // Sorted by slot_ea, strictly ascending and unique. Import identity comes
    // only from the PE import table (never from the .lst label or PE value).
    std::span<const EmitImportContract> imports;
    // Absolute non-IAT slots with their PE initial value; sorted by ea. Does
    // not contain IAT slots or executable-section dwords.
    std::span<const EmitAbsSlot> abs_slots;
    // Executable-section ranges; sorted by begin.
    std::span<const EmitCodeRange> code_ranges;
};

// Per-indirect-call-site record written to indirect_calls.tsv. For manual
// sites the ecx..edi/stack_args columns hold the candidate inference (or the
// override definition); `reason` is the manual reason and `note` carries the
// override note or the machine-readable ambiguity/unsupported detail.
struct IndirectCallRecord {
    guest_ea call_ea = 0;
    // Static absolute target slot for call(m_abs32); 0 otherwise.
    guest_ea target_ea = 0;
    bool has_abs_target = false;
    std::string mnemonic;
    std::string form;
    // reg | abs | mem | ebp (unknown for unsupported forms).
    std::string target_kind;
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    u8 stack_args = 0;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectSignatureAmbiguous;
    std::string note;
    // S2c-r2 audit fields (not written to the 15-column TSV).
    TargetResolution target_resolution = TargetResolution::NotAttempted;
    TargetAbiSource abi_source = TargetAbiSource::None;
    guest_ea resolved_ea = 0;
};

struct EmitAbiEntry {
    guest_ea ea = 0;
    const abi::BodyAbiResolution* abi = nullptr;
    bool label_only = false;
    // Diagnostic/analysis symbol name (group symbol or provenance name, e.g.
    // `_CxxThrowException(x,x)`). The x87 height dataflow uses it to recognize
    // known-noreturn call targets; empty means "unknown / not noreturn".
    std::string_view symbol;
};

struct EmitImportThunk {
    guest_ea entry_ea = 0;
    guest_ea slot_ea = 0;
};

// abi/eh-runtime.tsv disposition as seen by the emitter.
// AbortTrigger: direct call / tail-jmp to this EA emits the structured
//               noreturn `rt::seh_unimplemented` abort (never a guest call).
// Forbidden:    the EA is not a function; an emitted direct reference is a
//               build error (EmitResult::fatal_errors).
enum class EhTarget : u8 { None = 0, AbortTrigger, Forbidden };

struct EmitEhTarget {
    guest_ea ea = 0;
    EhTarget target = EhTarget::None;
    // Diagnostic group symbol / name (from the input group table).
    std::string_view symbol;
    // eh-runtime class value (e.g. continuation_thunk).
    std::string_view eh_class;
};

// Sorted by EA. Two-pass index: known group ABI + import thunk identity.
struct EmitIndex {
    std::span<const EmitAbiEntry> abis;
    std::span<const EmitImportThunk> imports;
    // Sorted by EA; covers every EA in abi/eh-runtime.tsv (including any
    // filtered not_generated entries that have no ABI entry).
    std::span<const EmitEhTarget> eh_targets;
};

struct EmitInput {
    guest_ea entry_ea = 0;
    // First byte of `hull`; 0 means entry_ea. May be below the entry when the
    // group has lower chunks (collapsed owner / proc chunk).
    guest_ea hull_base_ea = 0;
    std::span<const u8> hull;
    // Normal ranges (byte intervals). May include ranges below the entry and
    // need not start at the entry. Values outside any range are never decoded.
    std::span<const abi::CodeRange> ranges;
    // Mandatory frame/read-clear facts. Null means "no facts" (frame unknown,
    // no read-clear/stack evidence).
    const abi::BodyAbiFacts* facts = nullptr;
    // Signature/parameter/cleanup source. Only a generated resolution is used
    // for the signature; a non-generated one yields a manual function.
    const abi::BodyAbiResolution* abi = nullptr;
    const EmitIndex* index = nullptr;
    std::string_view symbol;
    std::string_view kind;
    std::string_view parent;
    std::string_view owner;
    bool import_thunk = false;
    bool extent_complete = true;
    // Manual DENY: the body ABI is ignored but the signature still comes from
    // `abi` when it is generated.
    bool abi_denied = false;
    std::string_view deny_reason;
    // S2c indirect calls: per-call-site manual definitions (lookup is by EA)
    // and absolute target slots whose call sites disagree on the signature.
    // `indirect_conflict_slots` must be sorted ascending (the emitter also
    // sorts/defends in run()); sites at a conflicting slot become manual
    // unless overridden.
    std::span<const IndirectOverride> indirect_overrides;
    std::span<const guest_ea> indirect_conflict_slots;
    // S2c-r2: target-resolution inputs (import contracts, PE initial slots,
    // executable ranges). Null keeps the S2c call-site-inference behavior.
    const EmitTargetIndex* target_index = nullptr;
    // Proved switch jump-table facts recovered by the extent layer. Empty
    // keeps the historical manual indirect-jump behavior.
    std::span<const SwitchTableFact> switch_tables = {};
};

struct EmitOptions {
    bool comments = true;
    bool shim_calls = true;
    // S2c-r2: diagnostic/test injection for the target worklist defensive
    // bound. 0 = derive from lattice height * block count; non-zero is only
    // used by guards (the driver never sets it).
    std::size_t target_worklist_update_limit = 0;
    // Opt-in mode: allow unresolved indirect calls to consume the current
    // pending stack even when pending_lost or at a block head/join. Runtime
    // resolve_fn validates the target signature. Defaults to strict (false).
    bool optimistic_indirect_pending = false;
};

struct DirectCallStackEvidence {
    guest_ea call_ea = 0;
    guest_ea target_ea = 0;
    std::size_t pending_slots = 0;
    bool all32 = false;
    bool pending_lost = false;
    bool live_typed = false;
    bool has_post_add_esp = false;
};

struct EmitResult {
    EmitStatus status = EmitStatus::ManualFunction;
    std::string definition;
    // Local manual spots (never includes the synthetic whole-function row).
    std::vector<ManualSpot> spots;
    std::optional<Reason> whole_reason;
    std::string detail;
    std::size_t decoded_insns = 0;
    std::size_t lowered_insns = 0;
    std::vector<ImportUse> imports;
    std::vector<IncompatibleCall> incompatible;
    // Direct-call pending stack evidence (reachable blocks only) for
    // indirect-register tail-forwarder arity closure.
    std::vector<DirectCallStackEvidence> direct_call_evidence;
    // S2c: one row per emitted indirect call site (sorted by call EA).
    std::vector<IndirectCallRecord> indirect;
    // Task5: one row per recognized indirect tail-jump site (sorted by site
    // EA). Kept separate from `indirect` so call-site conflict grouping and
    // call statistics are unchanged; the driver also accepts overrides at
    // these sites.
    std::vector<IndirectCallRecord> indirect_jumps;
    // S2c: invalid override definitions (driver must fail closed).
    std::vector<std::string> override_errors;
    // EH runtime guard: an emitted direct call / tail-jmp to a `not_generated`
    // EA. The driver fails closed (exit 2); never emitted as a guest call.
    std::vector<std::string> fatal_errors;
    // Manifest notes (no_ret, fallthrough_return, ret_imm_conflict, ...).
    std::vector<std::string> notes;
    // S2c-r2: the finite target worklist hit its defensive bound; resolvable
    // indirect target forms were left Unresolved (fallback).
    bool target_worklist_failed = false;
};

EmitResult emit_function(const EmitInput& input,
                         const EmitOptions& options = {});

// Signature/prototype text shared by the definition and the prototypes.
// `abi` may be null; only a generated resolution contributes parameters.
// Parameter names are the register names (ecx/edx/eax/ebx/esi/edi) followed by
// stack arguments argN.
std::string render_parameters(const abi::BodyAbiResolution* abi);
std::string render_signature(guest_ea ea, const abi::BodyAbiResolution* abi);
std::string render_prototype(guest_ea ea, const abi::BodyAbiResolution* abi);
// Canonical SignatureTag expression for the same prototype (dynamic dispatch
// table). Must use the exact return/parameter typing of render_signature().
std::string render_signature_tag(const abi::BodyAbiResolution* abi);

// Minimal support header (all stubs inline; safe to include repeatedly).
// Imports are sorted/deduplicated by (slot, arity).
std::string render_support_header(std::span<const ImportUse> imports);

}  // namespace age::engine::codegen::emit
