// Simplified body-based ABI extraction for skeleton generation.
//
// This is deliberately NOT the full unified semantic analysis: it consumes
// the normal ranges recovered by recover_function_extent, decodes each
// instruction with the Zydis-backed decoder, and records only:
//   - standard/EH EBP frame shape (prologue recognition),
//   - positive EBP-relative stack-argument operands (read/write/LEA),
//   - entry ECX/EDX read-before-write (instruction-level operand access),
//   - ret / ret imm and cleanup owner (ret_imm > 0 => Callee, else Caller),
//   - unsupported shape markers (frameless, incomplete extent, unsupported
//     control flow, 64-bit/FP stack arguments);
//   - entry live-in EBX/ESI/EDI parameters (plain GPR32 usercall registers).
//
// Unknown data instructions are not rejected: their operands still carry
// read/write and memory facts. Return types are carried as explicit ABI facts
// (manual overrides + a pure inference function); skeleton emitters decide
// separately when to consume them.
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/switch_facts.h"

namespace age::engine::abi {

enum class BodyFrameKind : u8 {
    Unknown = 0,
    Frameless,
    StandardEbp,
    EhEbp,
    EhPartial,
};

const char* body_frame_name(BodyFrameKind frame) noexcept;

// Return-kind ABI facts. 80-bit x87 values degrade to 64-bit double (there is
// no x87 software emulation); x87 is only a manual TSV spelling normalized to
// Double at parse time.
enum class ReturnKind : u8 {
    Unknown = 0,
    Void,
    U32,
    U64,
    Double,
};

enum class ReturnSource : u8 {
    Unconfirmed = 0,
    Manual,
    Inferred,
};

const char* return_kind_name(ReturnKind kind) noexcept;
const char* return_source_name(ReturnSource source) noexcept;

// Body-side return facts. Every flag defaults to false (fail-closed).
struct ReturnFacts {
    // Must-defined on all reachable normal returns (full 32-bit definitions;
    // CALL clobbers and 8/16-bit partial writes do not count).
    bool eax_must_defined_all_rets = false;
    bool edx_must_defined_all_rets = false;
    // Strict 64-bit pair domain: on all reachable rets EAX:EDX is the result
    // of a paired operation (mul/imul/div/idiv/cdq, add/sub/adc/sbb on EDX).
    bool u64_shape_evidence = false;
    // Every reachable normal ret has x87 net depth +1. Scan-side height
    // analysis treats calls as depth-neutral (delta 0).
    bool x87_net_depth_all_rets_plus1 = false;
    // At least one normal ret is reachable from entry.
    bool has_normal_ret = false;
    // All decoded rets are reachable, ret_imm is unique, x87 heights are
    // statically known/conflict-free, and every reachable ret has the same
    // x87 depth (EAX/EDX all-rets evidence is carried by the flags above).
    bool ret_sites_consistent = false;
};

// Evidence that the caller consumes a particular return register.
struct CallerReturnUse {
    bool eax_consumed = false;
    bool edx_consumed = false;
    bool st0_consumed = false;
};

// Pure return-kind inference. Manual non-Unknown wins unconditionally; auto
// inference fails closed unless normal, consistent ret sites exist. Void is
// never inferred automatically.
std::pair<ReturnKind, ReturnSource> infer_return_kind(
    const ReturnFacts& facts, const CallerReturnUse& caller,
    ReturnKind manual_kind);

struct BodyStackArg {
    u32 stack_off = 0;     // relative to first stack argument ([ebp+8])
    u32 ebp_disp = 8;      // [ebp + ebp_disp]
    // Widest observed operand width (0 = none). A confirmed dword slot may
    // still report an 8/16-bit observed width (the slot itself is 32-bit).
    u32 width_bits = 0;
    bool read = false;
    bool write = false;
    bool address_taken = false;
    // True when this 4-byte slot has an unsupported >32-bit (other than an
    // aligned 64-bit access occupying two complete dword slots), unknown-width,
    // overlapping, or slot-crossing access. Sub-width accesses inside the slot
    // are confirmed.
    bool width_unconfirmed = false;
};

// Body-only ABI facts. Unsupported shape markers are facts about the body,
// not policy decisions; resolve_body_abi turns them into generation status.
struct BodyAbiFacts {
    BodyFrameKind frame = BodyFrameKind::Unknown;
    bool frame_recognized = false;
    // True only for an EhEbp frame whose entry establishes EBP itself
    // (`push ebp; mov ebp, esp` followed by the C++ EH prologue shape). The
    // __SEH_prolog4 / __EH_prolog3* helper entry shapes leave EBP/ESP
    // establishment to the helper and keep this false. The unified
    // ESP/EBP stack-relation analysis may only trust the plain shape.
    bool eh_plain_prologue = false;
    // MSVC 16-byte aligned frame (`push ebx; mov ebx, esp; sub esp, 8 | push
    // ecx; push ecx; and esp, -16; add esp, 4; push ebp; mov ebp, [ebx+4];
    // mov [esp+4], ebp; mov ebp, esp`). Local frame stays StandardEbp while
    // entry stack arguments are addressed via [ebx+8+4k].
    bool fuzzy_sp_aligned = false;

    bool decode_failed = false;
    bool liveness_unknown = false;  // CFG liveness did not converge
    u32 decode_failures = 0;
    u32 decoded_insns = 0;
    u32 unsupported_control_flow_count = 0;
    u32 indirect_call_count = 0;

    bool eax_param = false;
    bool ecx_param = false;
    bool edx_param = false;
    bool ecx_push_dummy_excluded = false;
    bool edx_push_dummy_excluded = false;
    bool other_reg_param = false;
    u8 other_reg_mask = 0;  // Gpr32 bits for EBX/ESI/EDI

    std::vector<BodyStackArg> stack_args;  // sorted by stack_off
    u32 stack_span_bytes = 0;
    bool width_unconfirmed = false; // any stack slot not confirmed as 32-bit
    bool fp_stack_arg = false;          // any FP/vector stack access
    // True when an FP/vector stack access is wider than 32 bits (other than
    // an aligned 64-bit access spanning two complete dword slots) or crosses a
    // 4-byte slot boundary. In-slot 8/16/32-bit FP/vector accesses (e.g.
    // fnstcw/fldcw word access) observe the dword slot and stay confirmed.
    // Only such accesses force type_unconfirmed.
    bool fp_stack_arg_unconfirmed = false;
    bool wide_stack_arg = false;      // > 32-bit stack access
    bool indexed_stack_arg = false;   // indexed positive EBP operand
    bool unaligned_stack_arg = false; // positive EBP operand not 4-byte aligned

    // Frameless/ESP/tail shape facts (used by the all-functions lifecycle).
    bool has_esp_memory_access = false;
    // True when a frameless function has an ESP-based memory access that the
    // entry-ESP depth scan could not prove to be a declared entry stack
    // argument or a known local/outgoing window (LEA, indexed/segment form,
    // unknown join depth, a call with unavailable cleanup info, ...).
    // A known rel<4 access (e.g. `fstp [esp]` after `sub esp,8`) is a local
    // window: it is kept as an esp_relative manual spot by the emitter and
    // does not block ABI signature generation. Self no-ops such as
    // `lea esp,[esp]` / `mov esp,esp` are neither memory accesses nor facts.
    // Only this flag keeps a frameless function at unsupported frameless_esp.
    bool esp_memory_unresolved = false;
    bool has_indirect_jump = false;
    bool esp_tail_pattern = false;  // sub [esp+arg_0], imm; jmp direct target
    guest_ea esp_tail_target = 0;
    // StandardEbp/EhEbp tail-only thunk whose entry stack is provably intact
    // at the unique external direct `jmp` (ESP delta 0, no call, no body stack
    // args, no ESP memory access / address-taken argument). The generator may
    // merge the target's stack parameters and cleanup while keeping the
    // caller's own register ABI (complete_tail_stack_abi).
    bool entry_stack_tail_ok = false;
    guest_ea entry_stack_tail_target = 0;
    // GPR32 bitmask (gpr index bits) of registers that the caller body
    // definitely writes with a full 32-bit definition on every reachable path
    // before the unique entry-stack tail jmp. Used to decide whether a target
    // register parameter is forwarded from the caller input or from a body
    // definition (complete_tail_stack_abi).
    u8 entry_stack_tail_def_mask = 0;
    std::vector<guest_ea> direct_jump_targets;  // direct jmp targets, sorted/dedup

    bool has_ret = false;
    bool no_ret = false;
    bool ret_imm_unique = true;
    bool ret_imm_conflict = false;
    u16 ret_imm_bytes = 0;
    u32 ret_count = 0;
    bool cleanup_known = true;
    bool cleanup_callee = false;

    // Return-kind evidence (callee-side). All flags default false (fail-closed);
    // scan_body_function fills them from the decoded CFG. Note that x87 depth
    // treats a call as depth-neutral (delta 0): a call whose callee returns
    // Double is only modeled at the caller's emission site.
    ReturnFacts returns;
};

// True when a stack argument's type must stay unconfirmed: an unsupported
// >32-bit stack access (wider than 64, unconfirmed, or overlapping), or an
// FP/vector access wider than 32 bits (other than an aligned 64-bit arg) or
// crossing a 4-byte slot.
bool body_type_unconfirmed(const BodyAbiFacts& body);

// One direct call site and the explicit ECX/EDX write evidence seen before it,
// plus the caller-side return-use evidence seen after it.
// "explicit" means a visible-operand write (including LEA/POP/MOV/XOR), not
// hidden side effects such as the EDX:EAX write of MUL and not a CALL clobber.
// eax_consumed/edx_consumed are backward-liveness facts at the fallthrough
// instruction (ret counts as an EAX use only, never EDX). st0_consumed is
// positive evidence from the first x87 instruction in the same basic block
// (a sufficient condition: false means "no evidence", not "not consumed").
struct BodyCallSiteFact {
    guest_ea caller_ea = 0;
    guest_ea site_ea = 0;
    guest_ea target_ea = 0;
    bool ecx_write_same_block = false;
    bool ecx_write_upstream = false;
    bool edx_write_same_block = false;
    bool edx_write_upstream = false;
    bool eax_consumed = false;
    bool edx_consumed = false;
    bool st0_consumed = false;
};

struct BodyFunctionScan {
    BodyAbiFacts abi;
    std::vector<BodyCallSiteFact> direct_calls;
};

// Bytes for the function: `hull` starts at entry_ea and covers every normal
// range (gaps may be zero/arbitrary because only range bytes are decoded).
struct BodyInput {
    guest_ea entry_ea = 0;
    // First byte of `hull`; 0 means entry_ea. Ranges may extend below the
    // entry (e.g. a collapsed owner's chunks), but the first range must begin
    // at entry_ea so the entry instruction is decoded first.
    guest_ea hull_base_ea = 0;
    std::span<const u8> hull;
    std::span<const CodeRange> ranges;
    // Proved switch jump-table facts; empty keeps the legacy fail-closed
    // indirect-jump behavior.
    std::span<const codegen::SwitchTableFact> switch_tables = {};
};

struct CalleeX87Effect {
    u8 st0_inputs = 0;
    bool returns_double = false;
};

// Decode the normal ranges and extract body ABI facts + direct call sites.
// Returns false only for invalid input (empty ranges / range outside hull);
// decode failures are reported in BodyAbiFacts::decode_failed.
bool scan_body_function(
    const BodyInput& input, BodyFunctionScan* out, std::string* error,
    const std::map<guest_ea, CalleeX87Effect>* callee_x87_effects = nullptr);

bool extract_body_abi(const BodyInput& input, BodyAbiFacts* out,
                      std::string* error);

// Result of the simple caller-write completion for an unused entry register.
enum class BodyRegSource : u8 {
    None = 0,
    Body,
    CallerSameBlock,
    CallerUpstream,
    Manual,
    Inherited,
};

const char* body_reg_source_name(BodyRegSource source) noexcept;

struct BodyRegCompletion {
    BodyRegSource ecx_source = BodyRegSource::None;
    BodyRegSource edx_source = BodyRegSource::None;
    bool ecx_conflict = false;
    bool edx_conflict = false;
    u32 total_callers = 0;
    u32 ecx_writing_callers = 0;
    u32 edx_writing_callers = 0;
};

// ECX body param wins. Otherwise, when there is at least one direct caller:
// all callers writing => caller source; none writing => no evidence; a mix
// => conflict (no parameter added). No direct caller => no evidence.
// EDX is NEVER completed from callers: only the body read-before-write makes
// it a parameter (fastcall EDX is rare; caller scratch EDX must not become a
// parameter). Caller EDX write counts are still recorded for diagnostics.
BodyRegCompletion complete_unused_registers(
    const BodyAbiFacts& body, std::span<const BodyCallSiteFact> incoming);

// Minimal manual override: one group signature + an explicit member EA list.
// TSV format (LF; '#' comments and blank lines allowed):
//   GROUP <TAB> name <TAB> ecx <TAB> edx <TAB> stack_offsets <TAB>
//         cleanup <TAB> ret_imm <TAB> return_unconfirmed <TAB> [note]
//   REGS <TAB> group <TAB> eax,ebx,esi,edi,st0 (optional extra register params)
//   UNKNOWN <TAB> group <TAB> reasons        (optional unknown markers)
//   MEMBER <TAB> group <TAB> ea
//   DENY <TAB> reason <TAB> ea        (manual exclusion; body result ignored)
//   RET <TAB> group <TAB> kind [<TAB> note]    (group-level return kind)
//   RETEA <TAB> ea <TAB> kind [<TAB> note]     (single-EA, wins over RET)
//   VARARGS <TAB> ea <TAB> min_fixed_slots [<TAB> note]
// Verified minimum fixed stack arity of a variadic function. It does not
// change the body signature (the emitted function keeps every declared slot,
// including the address-taken variadic home slot so the body still compiles);
// it only lets a direct caller with Caller cleanup and ret_imm 0 omit trailing
// variadic slots while pending stack args >= min_fixed_slots.
// RETEA is restricted to EAs listed as MEMBER of a group; a RETEA for a
// non-member EA is rejected. There is no return-kind-only override record.
// `kind` is void/u32/u64/double/x87/unknown; x87 normalizes to Double.
// An invalid kind fails parsing. A RET/RETEA with kind != Unknown confirms the
// return and sets return_source = Manual. A known manual kind wins over body
// inference unconditionally; a manual Unknown kind leaves the body inference
// in charge (fail-closed).
// `stack_offsets` is "-" / "none" / empty or a comma-separated list of byte
// offsets relative to [ebp+8] (multiples of 4). `cleanup` is Caller/Callee/
// Unknown. `REGS` lists extra usercall register parameters (EAX/EBX/ESI/EDI)
// and the hidden x87 ST0 input parameter (`st0`; rendered as `double st0`).
// Repeating `st0` in the REGS list declares multiple hidden x87 stack inputs
// (`st0,st0` = two inputs: rendered/consumed as `double st1, double st0`,
// bottom-to-top).
struct ManualAbiSignature {
    std::string group;
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    bool st0 = false;
    u8 st0_inputs = 0;
    // Auto Callee ret-imm resolutions list every slot inside the cleanup span;
    // auto Caller resolutions list every slot up to their highest observed
    // offset. Manual and unconfirmed/wide/unaligned resolutions keep only the
    // observed slots (holes preserved).
    std::vector<u32> stack_offsets;
    CleanupOwner cleanup = CleanupOwner::Caller;
    u16 ret_imm_bytes = 0;
    bool return_unconfirmed = true;
    ReturnKind return_kind = ReturnKind::Unknown;
    ReturnSource return_source = ReturnSource::Unconfirmed;
    std::string unknown_reasons;
    std::string note;
};

struct ManualAbiOverride {
    std::map<std::string, ManualAbiSignature> groups;
    std::map<guest_ea, std::string> members;  // member EA -> group name
    std::map<guest_ea, std::string> denied;   // excluded EA -> reason code
    // Effective per-EA signatures for RETEA overrides; only populated for
    // member EAs and returned by find_manual_signature ahead of the group.
    std::map<guest_ea, ManualAbiSignature> ea_signatures;
    // Verified minimum fixed stack arity for variadic guest functions (VARARGS
    // records). Does not alter the body signature; consumed by the call gate.
    std::map<guest_ea, u32> varargs_min_fixed_slots;
};

bool parse_manual_overrides(std::string_view text, ManualAbiOverride* out,
                            std::string* error);
bool load_manual_overrides_file(const std::string& path,
                                ManualAbiOverride* out, std::string* error);
// Returns the signature for `ea`, or nullptr when not overridden.
const ManualAbiSignature* find_manual_signature(
    const ManualAbiOverride& overrides, guest_ea ea, std::string* group = nullptr);

// Resolved generation decision. Manual override wins over every body shape
// (including frameless/unsupported), because it is an explicit human contract.
struct BodyAbiResolution {
    bool generated = false;
    bool manual = false;
    std::string manual_group;
    bool ecx = false;
    BodyRegSource ecx_source = BodyRegSource::None;
    bool edx = false;
    BodyRegSource edx_source = BodyRegSource::None;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    bool st0 = false;
    u8 st0_inputs = 0;
    std::vector<u32> stack_offsets;
    // Stack parameters with their observed width (kept alongside the offset
    // list so FP/wide opaque placeholders and tail inheritance keep widths).
    std::vector<BodyStackArg> stack_params;
    CleanupOwner cleanup = CleanupOwner::Caller;
    u16 ret_imm_bytes = 0;
    bool ret_imm_unique = true;
    bool no_ret = false;
    bool return_unconfirmed = true;
    ReturnKind return_kind = ReturnKind::Unknown;
    ReturnSource return_source = ReturnSource::Unconfirmed;
    bool width_unconfirmed = false;
    bool type_unconfirmed = false;
    bool inherited = false;
    guest_ea inherited_from = 0;
    // Verified minimum fixed arity of a variadic stack-argument function.
    // 0 = not annotated (exact arity). When non-zero and smaller than the
    // declared stack slots, the trailing slots are the variadic home slots:
    // a direct caller-cleanup call with ret_imm 0 may omit them while it still
    // supplies at least this many 32-bit stack slots. The declared body
    // signature is never shortened, so the body keeps its address-taken slots.
    u32 varargs_min_fixed_slots = 0;
    // Comma-separated explicit unknown markers (e.g. caller_conflict_ecx)
    // carried into the skeleton comment when the function still generates.
    std::string unknown_reasons;
    std::string unsupported_reason;
    std::string unsupported_detail;
};

using ResolvedBodyAbi = BodyAbiResolution;

// Auto resolution only: when an inferred Callee body has a confirmed `ret imm`
// multiple of 4 and every observed stack slot is a confirmed aligned 32-bit
// slot inside that span, missing slots are filled so stack_offsets covers all
// `ret imm / 4` slots. An inferred Caller body with at least one observed slot
// fills the missing aligned dword slots from 0 through its highest observed
// offset. Manual overrides are never completed; unconfirmed/wide/unaligned
// shapes (and Callee out-of-range shapes) keep their sparse slot lists.
BodyAbiResolution resolve_body_abi(const BodyAbiFacts& body,
                                   const BodyRegCompletion& completion,
                                   const ManualAbiSignature* manual,
                                   bool extent_ok, bool extent_complete);

// Validate a VARARGS minimum-fixed-arity annotation against a resolved ABI.
// The declared body signature is never shortened: every slot from min_fixed
// through the highest declared offset must be an address-taken-only 32-bit
// stack slot (the variadic home slot the body leaks to its va_list consumer).
// Only the auto-resolved Caller-cleanup ret-imm-0 shape is accepted. Returns
// false and fills *error on any mismatch (fail-closed).
bool validate_varargs_min_fixed(const BodyAbiResolution& resolution,
                                u32 min_fixed_slots, std::string* error);

// Direct tail-inheritance target selection. `function_entries` must be sorted.
// The ESP `sub [esp+arg_0],imm; jmp target` pattern wins; otherwise a
// frameless no-ESP/no-indirect-jmp body with exactly one direct jump target in
// the known entries inherits that target. Returns inherit=false when no
// unambiguous in-corpus target exists.
struct BodyTailTarget {
    bool inherit = false;
    // True when the inheritance comes from the entry-stack-intact StandardEbp
    // thunk fact: the caller keeps its own register ABI and only merges the
    // target's stack parameters/cleanup (complete_tail_stack_abi).
    bool entry_stack = false;
    guest_ea target_ea = 0;
};
BodyTailTarget choose_tail_target(const BodyAbiFacts& body,
                                  std::span<const guest_ea> function_entries,
                                  guest_ea self_ea);
// Copy the target ABI shape into a tail caller. The caller is marked
// inherited/auto, and keeps the target's parameters/cleanup/ret imm/unknowns.
BodyAbiResolution inherit_tail_abi(const BodyAbiResolution& target,
                                   guest_ea target_ea);
// Merge the stack part of a tail target into the caller's own resolved ABI.
// Caller registers/body observations are preserved; an empty caller stack
// parameter list adopts the target's contiguous 32-bit stack slots and a
// no_ret tail-only caller adopts the target's cleanup/ret_imm. Anything
// inconsistent (non-contiguous/wide/unconfirmed target slots, varargs target,
// conflicting stack slots/cleanup when the caller has its own, incompatible
// known return kinds) fails closed with generated=false.
BodyAbiResolution complete_tail_stack_abi(const BodyAbiResolution& caller_own,
                                          const BodyAbiResolution& target,
                                          guest_ea target_ea,
                                          const BodyAbiFacts* caller_body = nullptr);

// Deterministic skeleton rendering shared by the generator and the synthetic
// guard. Names are ecx_arg / edx_arg / eax_arg / ebx_arg / esi_arg / edi_arg /
// argN (stack_off/4); the word "this" is never used as a parameter label.
std::string render_body_skeleton_definition(guest_ea ea,
                                            const std::string& symbol,
                                            const BodyAbiResolution& resolution,
                                            const BodyAbiFacts& body);

}  // namespace age::engine::abi
