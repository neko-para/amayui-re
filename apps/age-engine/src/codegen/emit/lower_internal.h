#pragma once
// Private internal header for the body C++ emitter (lower_*.cpp).
// Mechanically extracted from lower.cpp; not part of the public API.

#include "codegen/emit/lower.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "codegen/emit/tables.h"
#include "codegen/emit_util.h"
#include "codegen/ir.h"
#include "codegen/mmx_semantics.h"
#include "codegen/x87_semantics.h"
#include "runtime/dynamic_dispatch.h"

namespace age::engine::codegen::emit {
namespace lower_detail {
extern const std::string kIndent;
inline constexpr std::size_t kNpos = static_cast<std::size_t>(-1);
inline constexpr std::size_t kCycle = static_cast<std::size_t>(-2);

// Value GPRs: EAX ECX EDX EBX ESI EDI (ESP/EBP are frame registers).
inline constexpr u8 kValueGprMask = 0xCFu;
inline constexpr std::array<u8, 6> kValueGprs = {0, 1, 2, 3, 6, 7};
inline constexpr std::array<u8, 8> kAllValueRegs = {0, 1, 2, 3, 6, 7, 4, 5};
inline constexpr u8 kEaxBit = 1u << 0;
inline constexpr u8 kEcxBit = 1u << 1;
inline constexpr u8 kEdxBit = 1u << 2;

// Hard upper bound for an indirect-call candidate whose stack arguments are
// inferred from the pending window. Larger windows stay fail-closed.
//
// The runtime SignatureTag carries at most 60 parameters (two 64-bit words:
// return tag, arity and two bits per argument), and the inferred prototype
// may add the optional ecx parameter, so the stack-argument cap is 59.
inline constexpr std::size_t kMaxInferredStackArgs =
    ::age::runtime::dynamic_dispatch::kSignatureTagMaxArgs - 1;
static_assert(kMaxInferredStackArgs == 59);

// Known-noreturn CRT / runtime entry points, compared after removing the MSVC
// decoration: leading underscores, an `@<digits>` stdcall suffix and any
// parenthesized parameter list (`terminate(void)`,
// `_CxxThrowException(x,x)`).  Used only by the static x87 height dataflow to
// drop a provably-dead fallthrough edge.
bool is_known_noreturn_symbol(std::string_view symbol);

// Known-noreturn entry points that carry no descriptive CRT symbol in the ABI
// table. 0x004F1557 reports an invalid parameter (0xC0000417) and then calls
// TerminateProcess; its trailing `pop esi; retn` is unreachable.
bool is_known_noreturn_address(guest_ea ea);

// MSVC SEH frame helpers in the pinned AGE.EXE. `__SEH_prolog4` owns the EBP
// frame setup for a `push imm; push imm32; call __SEH_prolog4` entry;
// `__SEH_epilog4` performs the matching restore and is followed by ret[ imm].
inline constexpr guest_ea kSehProlog4HelperEa = 0x004F1230u;
inline constexpr guest_ea kSehEpilog4HelperEa = 0x004F1275u;
// MSVC C++ EH frame helpers in the pinned AGE.EXE. __EH_prolog3* entries are
// `push imm (frame size); mov eax, imm32 (handler); call helper` and the
// helper owns the EBP setup below EBP - (S + 0x1C); __EH_epilog3* calls end
// the function with ret[ imm].
inline constexpr guest_ea kEhProlog3HelperEas[] = {
    0x004EFA56u,
    0x004EFA89u,
    0x004EFABFu,
    0x004EFAF5u,
};
inline constexpr guest_ea kEhEpilog3HelperEa = 0x004EFB2Eu;
inline constexpr guest_ea kEhEpilog3GsEa = 0x004EFB42u;
inline constexpr guest_ea kEhEpilog3CatchGsEa = 0x004EFB51u;
// MSVC C++ EH funclet tail target: `mov eax, <state>; jmp ___CxxFrameHandler3`.
inline constexpr guest_ea kCxxFrameHandler3Ea = 0x004E7094u;
// MSVC CRT security cookie check preserves EAX in the caller.
inline constexpr guest_ea kSecurityCheckCookieEa = 0x004E73EBu;
// Dynamic frame-probe helpers: a call means the function's stack reservation
// is not the static `sub esp`/push depth, so a static frame_buf is unsafe.
inline constexpr guest_ea kAllocaProbeEa = 0x004E7480u;
inline constexpr guest_ea kAllocaProbe16Ea = 0x004EEB20u;
inline constexpr guest_ea kAllocaProbe8Ea = 0x004EEB36u;
// MSVC 64-bit divmod CRT helpers return quotient in EDX:EAX and remainder in
// EBX:ECX. Direct calls are lowered inline to rt::sdivmod64 / rt::udivmod64.
inline constexpr guest_ea kAlldvrmEa = 0x00506E20u;
inline constexpr guest_ea kAulldvrmEa = 0x004EE9D0u;
inline constexpr bool is_divmod64_helper(guest_ea ea) {
    return ea == kAlldvrmEa || ea == kAulldvrmEa;
}
// Host-resource safety cap for emitted static frame storage.
inline constexpr std::uint64_t kMaxFrameBytes = 64u * 1024u;

const char* reg_name(u8 index);

bool is_value_gpr(u8 index);

bool is_save_reg(u8 index);

bool is_push_imm_insn(const DecodedInsn& insn, bool want_imm32);

bool is_mov_eax_imm32(const DecodedInsn& insn);

bool is_eh_prolog3_helper_ea(guest_ea ea);

bool is_eh_epilog3_helper_ea(guest_ea ea);

// MSVC __EH_prolog3* entry:
//   push imm (frame size); mov eax, imm32 (handler); call __EH_prolog3*
bool is_eh_prolog3_entry(const std::vector<DecodedInsn>& insns,
                         std::size_t index);

// Tail shape: call __EH_epilog3[_GS|_catch_GS] immediately followed by ret.
bool is_eh_epilog3_tail(const std::vector<DecodedInsn>& insns,
                        std::size_t index);

// MSVC __SEH_prolog4 entry: push imm; push imm32; call __SEH_prolog4.
bool is_seh_prolog4_entry(const std::vector<DecodedInsn>& insns,
                          std::size_t index);

// Tail shape: call __SEH_epilog4 immediately followed by ret / ret imm.
bool is_seh_epilog4_tail(const std::vector<DecodedInsn>& insns,
                         std::size_t index);

// `mov esp, [ebp - d]` is the SEH handler's frame restore. Only this exact
// 32-bit ESP write from an unprefixed negative EBP displacement is eligible
// for the unreachable-block local-manual downgrade in frame_check().
bool is_mov_esp_from_ebp_disp(const DecodedInsn& insn);

u8 gpr_bit(u8 index);

u32 width_mask(u8 bits);

std::string hex_u32(u32 value);

// Compact literal used for frame_buf sizes/offsets (the array size is a
// plain constant like `0x30`, not the padded `0x00000030u` form).
std::string hex_compact(std::uint64_t value);

std::string local_slot_name(std::int32_t start);

struct FrameUsage {
    bool uses_frame = false;
    u32 frame_bytes = 0;
};

// Derive the FrameScope size from the body that was actually emitted.  Every
// frame_base() use is emitted either bare (reading EBP) or as
// "rt::frame_base() + 0x........u" (a [ebp-d] local access); the extent is the
// largest unsigned magnitude of those negative offsets, rounded up to 16 and
// at least 16 bytes when only the EBP anchor itself is read.
FrameUsage scan_frame_usage(const std::string& body);

std::string hex_u64(u64 value);

std::string hex_ea(guest_ea value);

// Unknown and U32 share the std::uint32_t emission form.
abi::ReturnKind effective_return_kind(abi::ReturnKind kind);

u8 resolution_st0_inputs(const abi::BodyAbiResolution& abi);

std::string hex8(u32 value);

std::string label_for(guest_ea value);

std::string mask_expr(const std::string& expr, u8 width);

// Even parity of the low byte (x86 PF).
std::string parity_even(const std::string& r);

bool forbidden_identifier(const std::string& token);

// Comments are C++ text too: never let a forbidden identifier token survive.
std::string comment_safe(const std::string& text);

// C++ string literal for emitted diagnostics (ASCII mnemonic/reason text).
std::string cpp_string_literal(const std::string& text);

bool fully_parenthesized(const std::string& text);

std::string strip_outer_parens(const std::string& text);

// Decode a GPR operand into its 32-bit parent plus the sub-register view.
bool gpr_parent(const Reg& reg, u8* parent, u8* width, u8* shift);

bool is_reg_class_supported(const Reg& reg);

bool is_gpr32_esp(const Operand& operand);

bool is_gpr32_ebp(const Operand& operand);

bool is_push_reg(const DecodedInsn& insn, u8* reg_out);

bool is_sub_add_esp_imm(const DecodedInsn& insn);

// Signed 32-bit delta of a structural `sub/add esp, imm` instruction.
// The normalized imm is unsigned (e.g. `add esp, -0x10` is 0xFFFFFFF0):
// narrow to int32_t first, then widen before negating to avoid overflow.
std::int64_t esp_imm_delta(const DecodedInsn& insn);

// F-class save-pair recovery (§3.1): only a plain 32-bit GPR push of a
// callee-saved register (ebx/esi/edi) can be a save token. EBP is the frame
// pointer and stays with the existing prologue/epilogue handling.
bool is_recoverable_save_push(const DecodedInsn& insn, u8* reg_out);

bool is_recoverable_save_pop(const DecodedInsn& insn, u8* reg_out);

// Caller-cleanup `pop r32`: only a plain 32-bit GPR pop can consume a
// materialized caller-cleanup slot. 16-bit and memory destinations keep the
// fail-closed PopWithoutPush path.
bool is_plain_r32_pop(const DecodedInsn& insn, u8* reg_out);

// Stack effects the token model does not represent stay fail-closed.
bool is_unmodeled_stack_effect(const DecodedInsn& insn);

// Bytes added to ESP by a plain add/sub esp, imm32/imm8, as a 4-byte word
// count (positive means ESP moves up). Returns false for a non-multiple-of-4
// adjustment or a non-plain form.
bool esp_adjust_word_delta(const DecodedInsn& insn, std::int64_t* delta);

bool is_mov_ebp_esp(const DecodedInsn& insn);

bool is_mov_esp_ebp(const DecodedInsn& insn);

bool is_lea_esp_ebp_neg(const DecodedInsn& insn);

bool is_plain_fuzzy_sp_insn(const DecodedInsn& insn);

bool is_mov_ebx_esp(const DecodedInsn& insn);

bool is_mov_esp_ebx(const DecodedInsn& insn);

bool is_esp_alu_imm_exact(const DecodedInsn& insn, Op op, u32 expected_imm);

bool is_bare_ebx_read_insn(const DecodedInsn& insn);

bool is_pop_ebx_exact(const DecodedInsn& insn);

bool match_fuzzy_sp_prologue(const std::vector<DecodedInsn>& insns,
                             std::size_t entry_index,
                             std::size_t* ebp_setup_idx);

// F1 (frame_register_read): the EhEbp SEH saved-ESP store
// `mov dword ptr [ebp - 0x10], esp` is structural only when the entry is an
// EhEbp frame and every decoded instruction of the function (all ranges,
// out-of-line chunks included) proves that the [ebp-0x10] slot is write-only:
// no read, no LEA address materialization and no other opening of its byte
// range. The slot has no reader on the normal lowering path (EH stays fully
// fail-closed today). If EH lowering is ever introduced this store must be
// materialized again: the saved ESP is part of the exception state.
inline constexpr std::int64_t kEhSavedEspSlotDisp = -16;
inline constexpr std::int64_t kEhSavedEspSlotBytes = 4;

bool is_eh_saved_esp_store(const DecodedInsn& insn);

// True when the operand is an EBP-relative memory access whose statically
// known byte interval overlaps the [ebp-0x10] saved-ESP slot. An indexed
// EBP access is attributed to its base displacement only (the dynamic index
// is not part of the slot's static identity); the displacement interval must
// still overlap for it to count.
bool operand_overlaps_eh_saved_esp_slot(const Operand& operand);

// PR (prologue push ecx): a leading StandardEbp `push ecx` run of `slots`
// instructions reserves the local byte range [ebp - 4*slots, ebp). An EBP
// relative memory operand is fail-closed evidence for that allocation only
// when its statically known byte interval (operand width) overlaps the range.
// Indexed EBP accesses are attributed to their base displacement; a width-less
// operand (LEA address materialization) is counted at its displacement byte.
bool operand_overlaps_leading_ecx_slots(const Operand& operand,
                                        std::size_t slots);

bool is_push_imm(const DecodedInsn& insn, u64* value);

bool is_fs0_read(const DecodedInsn& insn);

bool is_fs0_write(const DecodedInsn& insn, u8* reg_out);

// FS/GS segment memory is lowered to runtime helpers (S2c-FS). Other segment
// overrides and segment-register forms stay manual.
bool is_fsgs_segment(SegOverride segment);

bool is_lea_esp_esp(const DecodedInsn& insn);

const char* segment_helper_name(SegOverride segment);

bool is_self_mov_noop_insn(const DecodedInsn& insn);

bool is_self_lea_noop_insn(const DecodedInsn& insn);

bool is_disp_below_zero(const DecodedInsn& insn);

// S2 (pop_without_push): bounded epilogue interlude whitelist. MSVC places
// instructions that are not pop/leave between the restored callee-saved
// registers and `ret` (the GS cookie check, return-value writes, ...). Such
// instructions are lowered normally; they may only be stepped over while
// the backwards epilogue scan searches for the matching saved pops.
//
// The whitelist is deliberately narrow: only a direct return-value write to
// EAX (`xor eax, ...` / `mov eax, ...`) and the GS cookie check triple
// `mov r32,[ebp+neg]; xor r32,ebp; call direct` are recognized. `call` is
// only allowed as the last instruction of that triple. Everything that
// writes ESP/EBP, pushes, adjusts ESP, branches or is not lowered keeps
// breaking the scan (fail-closed).
inline constexpr std::size_t kMaxEpilogueInterludes = 32;

// Stack-neutral epilogue interlude base: no control flow, no push/pop/call/
// leave/ESP update and no write to ESP or EBP. Everything else is lowered
// normally; only the backwards epilogue scan steps over such instructions
// while looking for the restored callee-saved pops.
bool is_stack_neutral_interlude(const DecodedInsn& insn);

// Pure predicate used by the GS-cookie matcher and anywhere a single
// instruction must be proven safe without scanning context: stack-neutral
// interludes must also leave every callee-saved register untouched.
bool is_epilogue_noop(const DecodedInsn& insn);

bool is_epilogue_interlude(const DecodedInsn& insn);

// GS cookie check: `mov r32,[ebp+neg]; xor r32,ebp; call direct`.
bool is_gs_cookie_check(const DecodedInsn& first, const DecodedInsn& middle,
                        const DecodedInsn& last);

// MSVC /GS prologue: `mov r32, [abs32]; xor r32, ebp; mov [ebp+neg], r32`
// or the pushed-cookie form `...; push r32`. The absolute address is the
// security-cookie global (never hard-coded). The caller records the slot and
// the global for the paired epilogue proof.
struct GsCookiePrologueShape {
    u8 reg = 0;
    bool push_form = false;
    std::int32_t slot = 0;
    guest_ea global_ea = 0;
};

bool is_gpr32_reg(const Operand& operand, u8 index);

bool match_gs_cookie_prologue_shape(const DecodedInsn& first,
                                    const DecodedInsn& middle,
                                    const DecodedInsn& last,
                                    GsCookiePrologueShape* out);

// True when the memory operand opens the cookie slot (byte-range overlap).
// It is only used to prove that no non-cookie instruction touches the slot.
bool operand_overlaps_ebp_cookie_slot(const Operand& operand,
                                      std::int32_t slot);

std::vector<std::string> split_reason_tokens(const std::string& reasons);

bool is_allowed_unknown_reason(const std::string& token);

// Atomic instruction recognition. Only the forms with an explicit lowering
// are accepted; every other locked/atomic-looking form stays fail-closed with
// Reason::AtomicOp. All memory forms are 32-bit general-memory accesses (the
// runtime helpers use std::atomic_ref<std::uint32_t> on base() + address).
bool is_atomic_like(const DecodedInsn& insn);

bool is_atomic_reg32(const Operand& op);

bool is_atomic_mem32(const DecodedInsn& insn, const Operand& op);

bool is_supported_atomic_form(const DecodedInsn& insn);

// Manual instructions whose flag effect is known to be "does not write any of
// CF/ZF/SF/OF/PF" can be skipped by the §15 backward scan. Anything not listed
// here is conservatively treated as an unknown flag writer (blocks).
bool is_known_no_flag_mnemonic(const std::string& m);

// A decoded MMX mnemonic is only accepted when the instruction really uses
// MMX state.  SSE encodings share mnemonics (pand/por/.../movq/movd) but carry
// XMM operands and must stay on the fail-closed FpOrVector path.  EMMS is the
// only operandless form.
bool is_mmx_instruction(const DecodedInsn& insn);

enum class StringOpKind : u8 {
    None,
    Movs,
    Stos,
    Scas,
    Cmps,
    Unsupported,
};

struct StringOpPlan {
    StringOpKind kind = StringOpKind::None;
    u8 width = 0;
    u8 rep = 0;
};

// Recognize the whole string-instruction mnemonic family. Movs/stos have a
// direct lowering; scas/cmps and cold forms (lods/ins/outs/64-bit) stay
// Reason::StringOp fail-closed.
bool is_pause_hint(const DecodedInsn& insn);

bool is_cpuid_insn(const DecodedInsn& insn);

bool classify_string_op(const DecodedInsn& insn, StringOpPlan* plan);

bool function_contains_std(const std::vector<DecodedInsn>& insns);

// DF=0 direction-safety gate: a function containing `std` keeps every string
// op fail-closed because the lowering uses forward (+width) addressing.
bool string_op_lowerable(const DecodedInsn& insn, const StringOpPlan& plan,
                         bool has_std);

// S2c-r2: finite target lattice. Bottom < concrete Const/AbsSlot < Multi <
// Unknown; per register height <= 3, per-block state height <= 18.
enum class TargetValueKind : u8 {
    Bottom = 0,
    Const,
    AbsSlot,
    Multi,
    Unknown,
};

struct TargetValue {
    TargetValueKind kind = TargetValueKind::Bottom;
    u32 value = 0;
};

struct TargetState {
    bool valid = false;  // false == Bottom (no path / unprocessed)
    std::array<TargetValue, 6> regs{};
};

struct TargetResolutionInfo {
    TargetResolution resolution = TargetResolution::NotAttempted;
    // Note token: import <dll>!<key> | func 0x... | code 0x... | multi |
    // unresolved | not_attempted.
    std::string token = "not_attempted";
    guest_ea resolved_ea = 0;
    guest_ea slot_ea = 0;
    bool has_slot = false;
    std::string detail;
    bool form_resolvable = false;
};

TargetValue target_bottom();

TargetValue target_unknown();

TargetValue target_const(u32 value);

TargetValue target_abs_slot(u32 slot);

TargetValue target_multi();

bool target_value_equal(const TargetValue& a, const TargetValue& b);

TargetValue join_target_value(const TargetValue& a, const TargetValue& b);

bool target_state_equal(const TargetState& a, const TargetState& b);

TargetState join_target_state(const TargetState& a, const TargetState& b);

int target_reg_slot(u8 reg);

// Escaping for the target identity token in indirect_calls.tsv notes:
// % ; | and tab/CR/LF are percent-encoded (report decodes the same way).
std::string escape_target_identity(const std::string& text);

const char* import_contract_state_name(ImportContractState state);

struct PendingEntry {
    std::size_t push_index = kNpos;
    guest_ea push_ea = 0;
    u8 length = 0;
    u8 width_bits = 0;  // pushed width (stack width of the push instruction)
    std::string value;  // pN snapshot name
    std::string mnemonic;
    std::string op_class;
    std::string form;
    // Every original push instruction this pending slot derives from. A plain
    // Push entry has exactly one origin; a merged join Phi slot expands the
    // union of its predecessors' origins for diagnostics.
    std::vector<std::size_t> origins;
    // Address relative to the function-entry ESP (bytes) when known. Slot
    // writes through `[esp+disp]` match this exact depth, which keeps an
    // interleaved structural save push from shifting a pending alias.
    bool depth_known = false;
    std::int64_t depth = 0;
    bool save_like = false;
    bool is_addr_slot = false;
};

// Identity of a pending stack slot. Baseline dataflow propagates only when
// every predecessor has the exact same slot identities. The merge pass may
// replace an equal-arity join with Phi slots (one per stack position).
struct PendingRef {
    enum class Kind { Push, Phi, Reserve, Reuse, EspSlot };
    Kind kind = Kind::Push;
    std::size_t push_index = kNpos;  // Kind::Push
    std::size_t block = kNpos;       // Kind::Phi: join block index
    std::size_t slot = kNpos;        // Kind::Phi: stack slot from bottom 0
    std::size_t reserve_index = kNpos;  // Kind::Reserve: sub esp index
    std::size_t esp_alloc_index = kNpos;  // Kind::EspSlot: esp_slot_allocs_ index
    // Kind::Reuse: a write to a caller-cleanup residual slot reactivated the
    // slot as an active pending argument. The value is bound to the written
    // dword (lane 0 = low dword at the write address, lane 1 = high dword).
    std::size_t reuse_index = kNpos;
    u8 reuse_lane = 0;
    u8 width_bits = 0;               // Phi/Reserve are always 32
    std::vector<std::size_t> origins;
    bool depth_known = false;
    std::int64_t depth = 0;
    bool save_like = false;
    bool is_addr_slot = false;
};

bool pending_ref_same_identity(const PendingRef& a, const PendingRef& b);

bool pending_ref_stack_same_identity(const std::vector<PendingRef>& a,
                                     const std::vector<PendingRef>& b);

// Merge-pass fixed point also depends on the provenance of Phi slots: two
// stacks with the same slot identities but different origin sets must keep
// iterating until the origins have propagated too.
bool pending_ref_stack_same_with_origins(const std::vector<PendingRef>& a,
                                         const std::vector<PendingRef>& b);

// One caller-cleanup stack slot carried across the CFG. A slot created by a
// live direct CleanupOwner::Caller call inside the current block keeps the
// concrete push_index of its argument snapshot. A slot reached through a
// predecessor is `incoming`: its source may differ at a join (ambiguous), and
// it is therefore only consumable as a proven-dead discard.
struct CleanupSlot {
    std::size_t push_index = kNpos;
    // When created from a merged 32-bit PendingRef::Kind::Phi argument of a
    // direct caller-cleanup call, keep the Phi identity (join block index and
    // stack slot) so a matching same-block pop emits `pj_<block>_<slot>`.
    std::size_t phi_block = kNpos;
    std::size_t phi_slot = kNpos;
    bool ambiguous = false;
    bool incoming = false;
    // A slot left by a call-site-inferred (auto_inferred) indirect call: the
    // callee-cleanup contract is not proven, so only a volatile-register pop
    // (or a stack-pointer cleanup adjustment) may consume it.
    bool tentative = false;
    // True only for a slot created by a live direct CleanupOwner::Caller call
    // in the current block. Such a residual slot may be reactivated by a later
    // same-block [esp+disp] write; cross-block/inferred slots stay fail-closed
    // here.
    bool direct = false;
    // True for a direct caller-cleanup slot that originated from a
    // PendingRef::Kind::EspSlot (sub esp, N allocation) rather than a push/phi.
    bool esp_slot = false;
};

bool cleanup_stack_same(const std::vector<CleanupSlot>& a,
                        const std::vector<CleanupSlot>& b);

// How a direct call updates the pending stack model.
enum class DirectPendingEffect {
    ClearAll,  // old behaviour: drop every pending push (manual/gated/import/
               // non-relaxed/exact caller)
    PopSlots,  // pop exactly the top `slots` words (callee-cleanup)
    KeepAll,   // caller-cleanup surplus or zero-slot callee: guest stack
               // unchanged, later add esp / pop removes consumed slots
};

// True only for a plain 32-bit `add esp, imm` with a positive, 4-byte
// aligned delta. Returns the delta in words.
bool plain_add_esp_cleanup_delta(const DecodedInsn& insn,
                                 std::size_t* words);

bool pending_ref_is_32bit_source(const PendingRef& ref);

std::string pending_entry_value_expr(const PendingEntry& entry);

bool pending_entry_is_32bit_source(const PendingEntry& entry);

bool pending_ref_all_32(const std::vector<PendingRef>& pending);

bool pending_entry_all_32(const std::vector<PendingEntry>& pending);

// Pop `words` 32-bit pending slots from the top; fail closed (no change)
// unless every popped slot is a 32-bit push or a merged Phi slot.
bool try_pop_pending_words(std::vector<PendingRef>& pending,
                           std::size_t words);

bool try_pop_pending_words(std::vector<PendingEntry>& pending,
                           std::size_t words);

// A surplus pending stack (pending_count > declared slots) is allowed only
// when the callee's cleanup contract accounts for exactly the declared stack
// slots: callee-cleanup ret_imm == slots*4 (popping the top slots), or
// caller-cleanup with ret_imm == 0 (all arguments stay for explicit cleanup).
bool typed_surplus_abi_ok(const abi::BodyAbiResolution& abi, u32 slots);

// A stack parameter wider than one dword is admissible only as a confirmed,
// aligned 64-bit argument that occupies two complete dword slots. Callers pass
// it as two adjacent 32-bit pending pushes; all other wide (>64-bit or
// width-unconfirmed) observations stay fail-closed.
bool stack_arg_width_supported(const abi::BodyStackArg& arg);

// S2c indirect-call lowering decision, computed per call instruction after the
// pending flow and before push-snapshot usage is decided.
struct IndirectPlan {
    bool valid = false;  // an indirect call instruction was analyzed
    bool live = false;   // emit rt::resolve_fn<Fn>(target)(args...)
    bool has_override = false;
    bool has_abs_target = false;
    guest_ea abs_target = 0;
    guest_ea target_ea = 0;
    std::string target_expr;
    std::string target_kind;
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    u8 stack_args = 0;
    // Effective return kind of the resolved/overridden target (Unknown for
    // call-site inference without a known target ABI).
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectSignatureAmbiguous;
    std::string detail;
    std::string note;
    // S2c-r2 target-resolution audit (not output columns).
    bool target_attempted = false;
    TargetResolution target_resolution = TargetResolution::NotAttempted;
    bool target_abi_usable = false;
    TargetAbiSource abi_source = TargetAbiSource::None;
    guest_ea resolved_ea = 0;
    guest_ea target_slot = 0;
    bool has_target_slot = false;
    // Note token for the target field (import/func/code/multi/...).
    std::string target_identity = "not_attempted";
    // Ordered list of ignored same-block register writes (target ABI usable).
    std::string extra_ignored;
    // Target-analysis audit detail (written after the note prefix).
    std::string target_detail;
};

// P1b -> Task5: generalized indirect tail-jump plan. Covers the exact legacy
// absolute `FF 25 <disp32>` IAT form as well as non-indexed `jmp r32` /
// `jmp [base+disp]` targets. A dynamic target gets its signature from a
// site-level IndirectOverride (9-column TSV); a statically resolvable target
// (import contract / group ABI) keeps its own signature. Anything unproven
// stays Reason::IndirectJump manual (never guesses the caller's registers).
struct IndirectTailJumpPlan {
    bool recognized = false;
    bool live = false;
    bool consumes_pending = false;
    bool uses_entry_stack = false;
    bool has_override = false;
    bool has_abs_slot = false;
    guest_ea slot = 0;       // absolute memory target slot (has_abs_slot)
    guest_ea target_ea = 0;  // resolved static target / absolute slot (audit)
    std::string target_expr;
    std::string target_kind;  // reg | mem | abs
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    u8 stack_args = 0;
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    TargetResolution target_resolution = TargetResolution::NotAttempted;
    bool target_abi_usable = false;
    TargetAbiSource abi_source = TargetAbiSource::None;
    guest_ea resolved_ea = 0;
    std::string target_identity = "not_attempted";
    std::string target_detail;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectJump;
    std::string detail;
    std::string note;
};

// A validated switch jump-table site. The plan is derived from a SwitchTableFact
// and the decoded indirect-memory jmp instruction; `cases` is the dword-table
// value -> target map consumed by the C++ switch lowering.
struct SwitchJumpPlan {
    bool valid = false;
    guest_ea default_ea = 0;
    u8 index_reg = 0;
    SwitchShape shape = SwitchShape::DirectDword;
    std::vector<SwitchCaseFact> cases;
};

// Shared call-site signature inference for unresolved indirect calls and
// dynamic indirect tail jumps. The candidate values are written to audit
// records even when inference later fails closed.
struct CallSiteCandidate {
    bool ecx = false;
    bool edx = false;
    u8 stack_args = 0;
};

struct CallSiteSignature {
    bool ecx = false;
    bool edx = false;
    u8 stack_args = 0;
    bool ok = false;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectSignatureAmbiguous;
    std::string detail;
};

struct Block {
    std::size_t begin = 0;
    std::size_t end = 0;
    guest_ea start = 0;
    std::vector<std::size_t> succ;
    bool reachable = false;
};

struct MemPlan {
    enum class Kind {
        General,
        StackParam,
        FrameLocal,
        FrameIndexed,
        Segment,
        PendingSlot,
    };
    bool ok = true;
    Reason reason = Reason::FormUnsupported;
    std::string detail;
    Kind kind = Kind::General;
    SegOverride segment = SegOverride::None;
    u32 stack_off = 0;
    u8 arg_width = 32;
    u32 frame_offset = 0;
    u8 index_reg = 0;
    std::int32_t index_disp = 0;
    u32 index_scale = 1;
    u8 byte_offset = 0;
    bool is_lea = false;
    std::size_t pending_slot_index = kNpos;
};

// A clean function's [ebp-d] frame slots are promoted to real C++ locals.
// Overlapping byte ranges are merged into one slot and accessed with the same
// shift/mask merge rules as the argN stack parameters / partial GPR writes.
struct PromotedLocalSlot {
    std::int32_t start = 0;   // negative EBP displacement of the first byte
    std::uint32_t span = 0;   // backing-store width in bytes (1, 2, 4 or 8)
    u8 bits = 0;              // 8, 16, 32 or 64
    std::string name;         // local_<hex magnitude>
};

// Memory operand classification for x87 instructions. Stack arguments are
// C++ parameters (value bits, never a guest address); frame locals and general
// memory operands are passed by address. `arg_width` is the effective C++
// parameter width (32 or 64 bits).
struct X87MemPlan {
    enum class Kind {
        General,
        FrameLocal,
        FrameIndexed,
        StackParam,
        PendingSlot,
    };
    bool ok = true;
    Reason reason = Reason::FpOrVector;
    std::string detail;
    Kind kind = Kind::General;
    u32 frame_offset = 0;
    u8 index_reg = 0;
    std::int32_t index_disp = 0;
    u32 index_scale = 1;
    u32 stack_arg_off = 0;
    u8 arg_width = 32;
    u8 shift_bits = 0;
    bool split64 = false;
    std::size_t pending_slot_index = kNpos;
    std::size_t pending_slot_high_index = kNpos;
};

struct X87Action {
    enum class Kind {
        StLoad,
        MemLoad,
        StStore,
        MemStore,
        StArith,
        MemArith,
        StCompare,
        MemCompare,
        ComparePop2,
        Exchange,
        ControlLoad,
        ControlStore,
        StatusAx,
        StatusMem,
        Simple,
    };
    bool ok = true;
    Reason reason = Reason::FpOrVector;
    std::string detail;
    Kind kind = Kind::Simple;
    const X87Desc* desc = nullptr;
    u8 width = 0;
    u8 st_dst = 0;
    u8 st_src = 0;
    X87MemPlan mem;
};

bool x87_native_supported(const DecodedInsn& insn, const X87Desc& desc,
                          const X87Action& action);

struct ReadResult {
    bool ok = true;
    Reason reason = Reason::OpUnsupported;
    std::string detail;
    std::string expr;
};

struct InsnState {
    bool structural = false;
    bool structural_noop = false;
    bool clears_pending = false;
    bool prologue = false;
    // A recognized same-block out-argument `sub esp, N`: the reservation
    // appends N/4 pending slots instead of clearing the pending stack.
    std::size_t reserve_slots = 0;
    std::size_t reserve_owner = kNpos;
    std::int64_t reserve_push_bytes = 0;
    bool has_reserve_alias = false;
    bool reserve_alias_mov = false;
    u8 reserve_alias_reg = 0;
    std::int64_t reserve_alias_push_bytes = 0;
    bool save_push = false;
    bool save_pop = false;
    u8 save_pop_reg = 0;
    // Save push proven by recover_save_pairs_by_token(); that pass already
    // recorded its complete restore set, so mark_dominating_save_pops() must
    // not guess additional same-register pops for it.
    bool token_save_proven = false;
    bool manual_pre = false;
    Reason pre_reason = Reason::OpUnsupported;
    std::string pre_detail;
    bool primary_manual = false;
};

enum class FlagKind : u8 {
    None = 0,
    Cmp,
    Test,
    Add,
    Sub,
    And,
    Or,
    Xor,
    Inc,
    Dec,
    Neg,
    Shl,
    Shr,
    Sar,
    Rol,
    Sbb,
    Mul,
    Imul,
    Adc,
    Ror,
    Shld,
    Shrd,
    Rcr,
    Sahf,
    Bt,
};

// What a flag producer can contribute to one or more consumers. Expressions
// reference only immutable temporaries (or registers when the value is not
// needed by any consumer).
struct FlagInfo {
    FlagKind kind = FlagKind::None;
    u8 width = 32;
    std::string lhs;
    std::string rhs;
    std::string result;
    std::string cf_in;
    u32 count = 0;
};

struct FlagBits {
    bool has_cf = false;
    bool has_zf = false;
    bool has_sf = false;
    bool has_of = false;
    bool has_pf = false;
    std::string cf;
    std::string zf;
    std::string sf;
    std::string of;
    std::string pf;
};

bool cond_requires(Cond cond, bool* cf, bool* zf, bool* sf, bool* of,
                   bool* pf);

// Flag-bit bitmask used by the §15 backward scan.
inline constexpr u8 kFlagCf = 1u << 0;
inline constexpr u8 kFlagZf = 1u << 1;
inline constexpr u8 kFlagSf = 1u << 2;
inline constexpr u8 kFlagOf = 1u << 3;
inline constexpr u8 kFlagPf = 1u << 4;
inline constexpr u8 kFlagAll = kFlagCf | kFlagZf | kFlagSf | kFlagOf | kFlagPf;

struct ProducerMeta {
    FlagKind kind = FlagKind::None;
    u8 width = 32;
    u32 count = 0;
    // A variable count (CL) is unknown at compile time: consumers of this
    // producer's flags must fail closed instead of using a static formula.
    bool variable_count = false;
};

// How one instruction affects the tracked flags. `writes` includes bits that
// are written but left undefined (e.g. mul ZF); `defines` is the subset the
// emitter can actually compute.
struct FlagEffect {
    u8 writes = 0;
    u8 defines = 0;
    bool non_fallthrough = false;
};

struct ProducerPlan {
    bool active = false;
    bool need_lhs = false;
    bool need_rhs = false;
    bool need_result = false;
    bool cross = false;
    std::string lhs_temp;
    std::string rhs_temp;
    std::string result_temp;
};

struct ConsumerPlan {
    bool analyzed = false;
    bool ok = false;
    Reason reason = Reason::FlagPrevNoProduce;
    std::string detail;
    u8 required = 0;
    std::size_t src[5] = {kNpos, kNpos, kNpos, kNpos, kNpos};
    // Cross-block / branch-target flag merge: the bit is read from a
    // function-scope bool Phi variable assigned on each predecessor edge.
    std::string phi_expr[5];
    std::vector<std::pair<std::size_t, u8>> merge_sources;
};

struct FlagPhiEdge {
    std::size_t to = kNpos;
    std::string var;
    std::size_t producer = kNpos;
    u8 bit = 0;
};

enum class TargetKind : u8 { Unknown, Import, Typed, Unsupported };

struct TargetInfo {
    TargetKind kind = TargetKind::Unknown;
    guest_ea target_ea = 0;
    guest_ea slot_ea = 0;
    const abi::BodyAbiResolution* abi = nullptr;
    bool label_only = false;
    Reason reason = Reason::UnknownTarget;
    std::string detail;
};

struct CallGate {
    enum class Kind { LiveImport, LiveTyped, Gated };
    Kind kind = Kind::Gated;
    TargetInfo target;
    Reason reason = Reason::CalleeAbiUnsupported;
    std::string detail;
    u32 slots = 0;
    // Structured marker for the reliable typed callee, contiguous 32-bit
    // slots, pending_count < slots branch (never set for sparse callees or
    // for pending_count > slots). Only emit_tail_call may consume this.
    bool missing_stack_only = false;
    // cdecl-varargs import (contract is_cdecl_varargs + VarArgs) reached
    // through an absolute IAT-slot call: the argument window is the top
    // contiguous non-save-like pending segment. A save-like prefix below it
    // makes the call KeepAll so the caller's following add esp owns the
    // window and the prefix stays pending.
    std::size_t import_arg_window = 0;
    bool import_varargs_keep_all = false;
};

class Lowerer {
public:
    Lowerer(const EmitInput& input, const EmitOptions& options)
        : in_(input), opt_(options) {}

    EmitResult run();

private:
    // ---- setup ----
    EmitResult make_whole(Reason reason, std::string detail,
                          std::size_t decoded);
    std::string header_comment(EmitStatus status) const;
    bool decode_ranges();
    bool build_blocks();
    void compute_reachability();
    void structural_analysis();
    void mark_save_pairs();
    void recover_save_pairs_by_token();
    void mark_dominating_save_pops();
    void pair_shrink_wrapped_callee_saves();
    bool import_contract_stack_effect(const EmitImportContract& contract,
                                      u32* words) const;
    bool body_abi_stack_effect(const abi::BodyAbiResolution& abi,
                               u32* words) const;
    u32 callee_stack_effect(std::size_t call_index, bool* known) const;
    u32 callee_declared_stack_slots(std::size_t call_index,
                                    bool* known) const;
    std::size_t save_search(
        std::size_t block, std::size_t end_index, long depth, u8 target_reg,
        std::set<std::pair<std::size_t, long>>* active,
        std::map<std::pair<std::size_t, long>, std::size_t>* memo,
        long* budget, bool* hit_cycle);
    long call_arg_estimate(std::size_t index) const;
    bool register_written_before(std::size_t push_index, u8 reg) const;
    bool register_written_between(std::size_t push_index, std::size_t pop_index,
                                  u8 reg) const;
    bool frame_check(Reason* reason, std::string* detail);
    void analyze_esp_slot_addrs();
    bool is_unreachable_frame_reset(std::size_t index) const;
    // Same exact `mov esp, [ebp-d]` shape in a block forward-reachable from the
    // entry (an SEH handler frame reset on a live path -> structured abort).
    bool is_reachable_frame_reset(std::size_t index) const;
    bool check_instruction(std::size_t index);
    bool check_mmx_instruction(std::size_t index);
    void compute_frame_depth();
    void plan_frame_usage();
    bool block_local_push_slot_write(std::size_t index,
                                     const Operand& operand,
                                     u8 shape_width) const;
    void plan_packed_stack_args();
    std::optional<u32> frame_buffer_offset(std::int32_t disp,
                                           u8 width_bits) const;
    bool is_indexed_frame_form(const DecodedInsn& insn, const MemOperand& mem,
                               u8 width_bits, bool width64_allowed) const;
    std::string frame_indexed_offset_expr(u8 index_reg, std::int32_t disp,
                                          u32 scale, u8 width_bits) const;
    bool classify_stack_arg_lea(const MemOperand& mem, u32* stack_off,
                                u8* byte_offset) const;
    const PromotedLocalSlot* find_promoted_local(std::int32_t disp, u8 width,
                                                 u32* shift_bits) const;
    std::string promoted_local_read(const PromotedLocalSlot& slot,
                                    u32 shift_bits, u8 width) const;
    std::string promoted_local_write(const PromotedLocalSlot& slot,
                                     u32 shift_bits, u8 width,
                                     const std::string& value) const;
    TargetInfo resolve_target(guest_ea target) const;
    void analyze_esp_depth();
    void analyze_stack_relations();
    bool std_stack_anchors_active() const;
    bool eh_plain_frame() const;
    bool std_esp_relation_known(std::size_t index,
                                std::int64_t* ebp_delta) const;
    bool std_esp_mem_to_ebp(std::size_t index, const MemOperand& mem,
                            std::int32_t* ebp_disp) const;
    void analyze_gpr_definitions();
    void analyze_call_target_definitions();
    bool classify_esp_stack_arg(const DecodedInsn& insn, const MemOperand& mem,
                                u8 access_bits, u32* stack_off,
                                u8* byte_offset) const;
    bool classify_esp_x87_stack_arg(const DecodedInsn& insn,
                                    const MemOperand& mem, u8 access_bits,
                                    u32* arg_off, u8* arg_width,
                                    u8* shift_bits) const;
    MemPlan plan_memory(const DecodedInsn& insn, const Operand& operand,
                        bool is_lea) const;
    bool find_x87_stack_arg(u32 relative, u8 access_bits, u32* arg_off,
                            u8* arg_width, u8* shift_bits,
                            bool* split64 = nullptr) const;
    X87MemPlan plan_x87_memory(const DecodedInsn& insn,
                               const Operand& operand) const;
    X87Action classify_x87(const DecodedInsn& insn,
                           const X87Desc& desc) const;
    void analyze_x87_heights();
    bool is_noreturn_direct_call(std::size_t index) const;
    bool is_noreturn_block_end(std::size_t block) const;
    bool x87_step_valid(const DecodedInsn& insn, const X87Desc& desc,
                        int depth) const;
    std::string x87_stack_read(const X87MemPlan& plan, u8 width) const;
    std::string x87_stack_write(const X87MemPlan& plan, u8 width,
                                const std::string& value) const;
    std::string x87_memory_address(const X87MemPlan& plan,
                                   const MemOperand& mem) const;
    bool lower_x87(std::size_t index, const X87Action& action,
                   std::string& code, Reason* fail_reason,
                   std::string* fail_detail);
    std::string read_mmx64(const DecodedInsn& insn,
                           const Operand& operand) const;
    bool write_mmx64(const Operand& dst, const std::string& value_expr,
                     const DecodedInsn& insn, std::string& code,
                     Reason* fail_reason, std::string* fail_detail) const;
    bool lower_mmx(std::size_t index, const DecodedInsn& insn, MmxKind kind,
                   std::string& code, Reason* fail_reason,
                   std::string* fail_detail);
    bool find_stack_param(u32 offset, u32* width_bits) const;
    bool find_declared_stack_param(u32 offset, u32* width_bits) const;
    bool find_stack_param_covering(u32 relative, u32* arg_off, u32* width_bits,
                                   bool* width_unconfirmed,
                                   u8* byte_offset) const;
    bool find_declared_stack_param_covering(u32 relative, u32* arg_off,
                                            u32* width_bits,
                                            bool* width_unconfirmed,
                                            u8* byte_offset) const;
    bool frame_recognized() const;
    bool fuzzy_sp_aligned() const;
    bool is_abi_param_reg(u8 reg) const;
    bool entry_in_range(guest_ea ea) const;
    std::size_t next_contiguous(std::size_t index) const;
    std::size_t block_of_insn(std::size_t index) const;
    bool is_cxx_frame_handler3_funclet_tail(std::size_t index) const;
    // The same exact `mov eax, imm32(state, 4-aligned); jmp ___CxxFrameHandler3`
    // shape without the "block must be unreachable" precondition.
    bool is_cxx_frame_handler3_funclet_tail_shape(std::size_t index) const;
    bool is_seh_handler_stub_establisher_frame_load(std::size_t index) const;
    std::size_t fallthrough_block(std::size_t block_index) const;
    std::size_t block_for_start(guest_ea ea) const;
    void mark_primary(guest_ea ea);
    void add_spot(guest_ea ea, u8 length, const std::string& mnemonic,
                  Reason reason, const std::string& detail,
                  const std::string& op_class, const std::string& form,
                  const std::string& action);

    // ---- values / memory ----
    std::string new_temp();
    ReadResult read_reg(const Reg& reg) const;
    ReadResult read_operand(const Operand& operand, const DecodedInsn& insn,
                            bool is_lea) const;
    std::string read_address(const MemOperand& mem) const;
    bool assign_gpr(const Reg& reg, const std::string& value_expr,
                    std::string& code, Reason* fail_reason,
                    std::string* fail_detail);
    bool write_memory(const Operand& dst, const std::string& value_expr,
                      const DecodedInsn& insn, std::string& code,
                      Reason* fail_reason, std::string* fail_detail);

    // ---- flags (§15) ----
    FlagBits bits_for(const FlagInfo& info) const;
    ProducerMeta meta_for_insn(const DecodedInsn& insn) const;
    FlagEffect flag_effect_for(std::size_t index, bool carry_lowered) const;
    void analyze_flags();
    bool scan_flag_sources(std::size_t consumer_index, u8 required,
                           ConsumerPlan* plan) const;
    static bool bit_components(FlagKind kind, u8 width, u32 count, u8 bits,
                               bool* need_lhs, bool* need_rhs,
                               bool* need_result);
    static bool cond_required_bits(Cond cond, u8* bits);
    std::string bit_expr_from_info(const FlagInfo& info, u8 bit) const;
    FlagInfo producer_info_for_plan(std::size_t index) const;
    bool resolve_flag_merge(std::size_t consumer_index, u8 required,
                            ConsumerPlan* plan);
    void emit_flag_phi_edge(std::size_t from, std::size_t to,
                            std::string& code,
                            const std::string& indent) const;
    bool condition_from_plan(std::size_t index, std::string* condition) const;
    bool cf_from_plan(std::size_t index, std::string* cf_expr) const;
    bool call_gate_reliable(const abi::BodyAbiResolution& abi) const;
    std::string blocking_unknown_reasons(
        const abi::BodyAbiResolution& abi) const;
    std::vector<u32> callee_stack_offsets(
        const abi::BodyAbiResolution& abi) const;
    u32 callee_stack_slots(const abi::BodyAbiResolution& abi) const;
    abi::ReturnKind caller_return_kind() const;
    void emit_return_value(std::string& code, bool placeholder = false) const;
    abi::ReturnKind group_abi_return_kind(guest_ea target_ea) const;
    abi::ReturnKind resolved_target_return_kind(
        const TargetResolutionInfo& info) const;
    abi::ReturnKind call_return_kind(std::size_t index) const;
    bool group_abi_st0(guest_ea target_ea) const;
    u8 call_st0_input(std::size_t index) const;

    // ---- calls / pending ----
    void compute_push_usage();
    bool register_dead_after(std::size_t index, u8 reg) const;
    bool direct_caller_cleanup_call(
        std::size_t index, const std::vector<PendingRef>& pending) const;
    // True for a live, target-resolved indirect call whose callee ABI is
    // caller-cleanup cdecl (ret_imm == 0). The consumed argument pushes stay
    // on the guest stack and are tracked as CleanupSlots like a direct call.
    bool indirect_caller_cleanup_call(std::size_t index,
                                      const IndirectPlan& plan) const;
    void compute_pending_flow();
    void compute_pending_lost_taint(const std::vector<bool>& conflict,
                                    std::vector<bool>& lost) const;
    bool pending_merge_eligible(std::size_t block,
                                const std::vector<std::size_t>& preds,
                                const std::vector<bool>& lost) const;
    std::vector<PendingRef> simulate_pending(
        std::size_t block, const std::vector<PendingRef>& in,
        std::vector<PendingRef>* retired_out = nullptr) const;
    std::vector<PendingRef> simulate_pending_range(
        std::size_t block, const std::vector<PendingRef>& in,
        std::size_t end_index,
        std::vector<PendingRef>* retired_out = nullptr) const;
    // S2c: does a join-truncated pending stack remain unreliable after this
    // block? Mirrors simulate_pending's clear/retain conditions.
    bool simulate_pending_lost(std::size_t block, bool lost) const;
    // S2c indirect calls.
    const IndirectOverride* find_indirect_override(guest_ea call_ea) const;
    bool visible_reg_written_before(std::size_t index, u8 reg) const;
    bool visible_reg_written_in_block(std::size_t index, u8 reg) const;
    // R2: same-block register definition: explicit visible writes plus the
    // ABI return-register writes of earlier non-structural calls in the block
    // (U32/Unknown -> eax, U64 -> eax+edx, Double -> no GPR, Void -> none).
    bool register_defined_in_block(std::size_t index, u8 reg) const;
    bool push_is_save_like(std::size_t push_index) const;
    bool indirect_target_ok(const DecodedInsn& insn, std::string* expr,
                            std::string* target_kind, std::string* detail,
                            bool* has_abs, guest_ea* abs_ea) const;
    // S2c-r2 target resolution (finite lattice worklist + slot/constant
    // resolution + target ABI lookup/consistency).
    void analyze_indirect_targets();
    TargetState apply_target_transfer(TargetState state, std::size_t index) const;
    void target_analysis_written_slots();
    bool target_abs_slot_written(guest_ea slot) const;
    TargetResolutionInfo resolve_indirect_target_value(
        std::size_t index, const TargetState& state) const;
    TargetResolutionInfo resolve_indirect_target_slot(
        guest_ea slot, bool from_abs_operand, guest_ea abs_operand) const;
    TargetResolutionInfo resolve_indirect_target_constant(
        u32 value, guest_ea source_slot, bool has_source_slot) const;
    const EmitImportContract* find_import_contract(guest_ea slot) const;
    const EmitAbsSlot* find_abs_slot(guest_ea slot) const;
    bool target_in_code_range(guest_ea ea) const;
    bool target_group_abi_usable(guest_ea target_ea, u32* slots,
                                 bool* required, std::string* detail) const;
    bool target_import_abi_usable(const EmitImportContract& contract,
                                  u32* slots, std::string* detail) const;
    bool target_register_available(std::size_t call_index, u8 reg,
                                   u8 target_reg, bool target_is_reg) const;
    bool target_register_extra(std::size_t call_index, u8 reg,
                               u8 target_reg, bool target_is_reg) const;
    std::string target_extra_ignored(std::size_t call_index, u8 required_mask,
                                     u8 target_reg, bool target_is_reg) const;
    std::string format_target_note(const IndirectPlan& plan,
                                   const std::string& old_detail) const;
    void analyze_indirect_calls();
    bool indirect_tail_jump_shape(const DecodedInsn& insn, std::string* expr,
                                  std::string* target_kind, bool* has_abs,
                                  guest_ea* abs_ea,
                                  std::string* detail) const;
    bool entry_iat_stack_args_ok(u32 slots, std::string* detail) const;
    u8 push_width_at(std::size_t push_index) const;
    void analyze_switch_jumps();
    void analyze_indirect_tail_jumps();
    CallSiteCandidate call_site_candidates(
        std::size_t index, std::size_t block,
        const std::vector<PendingRef>& pending) const;
    CallSiteSignature infer_call_site_signature(
        std::size_t index, std::size_t block,
        const std::vector<PendingRef>& pending, bool pending_lost,
        bool tail_jump, bool has_abs_target, guest_ea abs_target) const;
    void infer_indirect_call(std::size_t index, std::size_t block,
                             const std::vector<PendingRef>& pending,
                             bool pending_lost,
                             std::size_t reliable_suffix_len,
                             IndirectPlan* plan);
    void emit_indirect_call(std::size_t index, std::string& code);
    PendingEntry pending_from_index(std::size_t push_index) const;
    PendingEntry pending_from_ref(const PendingRef& ref) const;
    PendingRef pending_ref_from_push(std::size_t push_index) const;
    PendingRef pending_ref_from_reserve(std::size_t reserve_index,
                                        std::size_t slot) const;
    PendingRef pending_ref_from_reuse(std::size_t write_index,
                                      std::size_t lane) const;
    void append_reserve_refs(std::vector<PendingRef>& pending,
                             std::size_t reserve_index) const;
    void append_esp_slot_refs(std::vector<PendingRef>& pending,
                              std::size_t alloc_index) const;
    void materialize_esp_slots(std::size_t alloc_index);
    std::size_t classify_arg_reserve(std::size_t index) const;
    void invalidate_reserve_candidates();
    bool reserve_block_consumed(std::size_t sub_index) const;
    bool esp_pending_alias_info(const DecodedInsn& insn,
                                const Operand& operand,
                                std::int64_t* low_depth, u8* lanes,
                                u8* width_bits) const;
    bool esp_relative_pending_write_shape(const DecodedInsn& insn,
                                          const Operand& operand,
                                          u8* width_bits) const;
    bool esp_pending_relative_slot(const Operand& operand,
                                   std::size_t* low_index, u8* lanes,
                                   u8* width_bits) const;
    bool reserve_pending_slot_info(const DecodedInsn& insn,
                                   const Operand& operand,
                                   std::size_t* owner,
                                   std::int64_t* push_bytes,
                                   std::size_t* low_slot, u8* lanes,
                                   u8* width_bits) const;
    void esp_alias_pending_ref_indices(
        const DecodedInsn& insn, std::size_t index,
        const std::vector<PendingRef>& pending,
        std::vector<std::size_t>* out) const;
    std::string reserve_slot_name(guest_ea reserve_ea,
                                  std::size_t slot) const;
    std::string reuse_slot_name(guest_ea write_ea, std::size_t lane) const;
    void materialize_reserve_slots(std::size_t sub_index, std::string& code);
    void invalidate_reserve_owner(std::size_t sub_index);
    std::string pending_phi_name(guest_ea block_start, std::size_t slot) const;
    u8 pending_width(const PendingRef& ref) const;
    bool pending_is_save_like(const PendingRef& ref) const;
    guest_ea pending_origin_ea(const PendingRef& ref) const;
    std::size_t non_save_pending_count(
        const std::vector<PendingRef>& pending) const;
    std::size_t non_save_pending_count(
        const std::vector<PendingEntry>& pending) const;
    void pop_non_save_pending(std::vector<PendingRef>& pending) const;
    void pop_non_save_pending(std::vector<PendingEntry>& pending) const;
    void emit_pending_merge_edge(std::size_t from, std::size_t to,
                                 std::string& code,
                                 const std::string& indent);
    void clear_pending_with_spots(guest_ea at_ea, const std::string& detail,
                                  std::string& code);
    CallGate evaluate_call_gate(std::size_t index, guest_ea target,
                                std::size_t pending_count,
                                bool pending_all_32,
                                std::size_t non_save_count = kNpos) const;
    DirectPendingEffect direct_pending_effect(
        std::size_t index, const CallGate& gate,
        std::size_t pending_count) const;
    bool indirect_varargs_keep_all(const IndirectPlan& plan,
                                   const std::vector<PendingRef>& pending) const;
    std::vector<std::string> live_typed_arguments(
        const abi::BodyAbiResolution& abi,
        std::string* va_setup = nullptr);
    void record_gate_diagnostics(const TargetInfo& target, guest_ea site_ea,
                                 u8 site_length, const std::string& mnemonic,
                                 std::string& code);
    void emit_manual_marker(std::string& code, guest_ea ea,
                            const std::string& mnemonic, Reason reason) const;
    void emit_manual_trap(std::string& code, guest_ea spot_ea,
                          const std::string& mnemonic, Reason reason) const;
    void emit_push_snapshot(std::size_t index, const std::string& value,
                            std::string& code);
    // EH runtime table lookup (sorted span). Null / None when the index is
    // null, the EA is absent, or the site is structural / the alloca16
    // special case (both remain exempt from the trigger rule).
    const EmitEhTarget* find_eh_target(guest_ea ea) const;
    EhTarget eh_target_for(guest_ea ea) const;
    const EmitEhTarget* eh_target_for_site(std::size_t index) const;
    void emit_eh_unimplemented(std::string& code, guest_ea target_ea,
                               std::string_view name) const;
    void record_eh_forbidden(std::size_t site_index,
                             const EmitEhTarget& target,
                             std::string_view form);
    // Returns true when the call site terminated the block with a structured
    // EH abort (or a forbidden-target fatal error).
    bool emit_direct_call(std::size_t index, std::string& code);
    bool try_inline_intra_function_call(std::size_t call_index,
                                         guest_ea target, std::string& code);
    void emit_tail_call(std::size_t index, const TargetInfo& target,
                        std::string& code);
    void handle_manual_call(std::size_t index, Reason reason,
                            const std::string& detail, std::string& code,
                            bool tail = false);
    void handle_manual_instruction(std::size_t index, Reason reason,
                                   const std::string& detail,
                                   std::string& code);
    void handle_control(std::size_t block_index, std::size_t index,
                        std::string& code);
    bool lower_instruction(std::size_t index, std::string& out,
                           Reason* fail_reason, std::string* fail_detail);
    void emit_body(std::string* body);

    const EmitInput& in_;
    EmitOptions opt_;
    EmitResult result_;
    std::string signature_;
    const abi::BodyAbiResolution* abi_ = nullptr;
    bool have_abi_ = false;

    struct Interval {
        guest_ea begin = 0;
        guest_ea end = 0;
    };
    std::vector<Interval> intervals_;
    guest_ea hull_base_ = 0;
    std::vector<DecodedInsn> insns_;
    std::map<guest_ea, std::size_t> index_by_ea_;
    std::size_t entry_index_ = kNpos;

    std::vector<Block> blocks_;
    std::size_t entry_block_ = kNpos;
    std::map<guest_ea, std::size_t> block_by_start_;
    std::vector<InsnState> states_;
    std::vector<std::size_t> insn_block_;
    std::vector<std::vector<std::size_t>> block_preds_;
    // Frameless entry-ESP depth: D(i) = ESP(i) - ESP(entry), bytes.
    // esp_delta_before_[i] is the value before instruction i executes; known
    // only when the CFG program point is proven (only populated for frameless
    // functions; EBP frames never consult it).
    std::vector<std::int64_t> esp_delta_before_;
    struct EspSlotAlloc {
        std::size_t sub_index = kNpos;
        u32 bytes = 0;
        u32 frame_neg_offset = 0;
        bool is_aligned_4 = true;
    };
    std::vector<EspSlotAlloc> esp_slot_allocs_;
    std::unordered_map<std::size_t, std::size_t> esp_slot_by_sub_;
    std::unordered_map<std::size_t, std::size_t> esp_slot_by_mov_;
    std::unordered_map<std::size_t, std::int64_t> dyn_esp_read_insns_;
    struct ActiveEspAlloc {
        std::size_t alloc_index = kNpos;
        std::size_t push_after = 0;
        bool operator==(const ActiveEspAlloc&) const = default;
    };
    std::vector<std::vector<ActiveEspAlloc>> esp_alloc_in_;
    std::vector<std::vector<ActiveEspAlloc>> esp_alloc_out_;
    struct CallEspSlotFeed {
        std::size_t alloc_index = kNpos;
        std::size_t push_after_sub = 0;
    };
    std::unordered_map<std::size_t, std::vector<CallEspSlotFeed>> call_esp_slot_feed_;
    std::vector<bool> esp_delta_known_;
    bool esp_depth_active_ = false;
    // CFG-level "an unverified stack-pointer adjustment precedes this
    // instruction" state. Filled by analyze_indirect_tail_jumps() before
    // infer_call_site_signature() and emit_tail_call() read it through the
    // shared entry_stack_prefix_neutral() predicate.
    std::vector<bool> unverified_sp_before_;
    // Unified StandardEbp stack anchor relation (ESP = EBP + delta / dyn_esp
    // + delta / unknown) before each instruction. Independent of the legacy
    // esp_delta_* fields, which stay untouched.
    struct StackRelation {
        u8 anchor = 0;  // 0 unknown, 1 EBP frame base, 2 entry ESP, 3 dyn_esp
        std::int64_t delta = 0;
    };
    std::vector<StackRelation> stack_rel_before_;
    bool stack_rel_valid_ = false;
    // Must-defined GPR mask (full 32-bit body definitions on all reachable
    // paths) before each instruction; guards tail register-input forwarding.
    std::vector<u8> gpr_def_before_;
    // Must-defined GPR mask before each instruction for indirect call target
    // inference: includes declared entry parameters and call return-kind
    // definitions, and propagates across predecessor edges (must-def join).
    std::vector<u8> call_target_def_before_;
    std::vector<std::vector<PendingRef>> pending_in_;
    std::vector<std::vector<PendingRef>> pending_out_;
    std::vector<std::vector<PendingRef>> retired_in_;
    std::vector<std::vector<PendingRef>> retired_out_;
    std::vector<bool> pending_join_conflict_;
    // Acyclic equal-arity join slot merge (final state after the merge pass).
    std::vector<bool> pending_merge_join_;
    std::vector<std::size_t> pending_merge_arity_;
    std::vector<bool> pending_cyclic_;
    // S2c: pending is lost at this block's entry (join truncation or an
    // upstream lost block); cleared by stack resets in the same model.
    std::vector<bool> pending_lost_;
    // pending_lost state at each call instruction as seen by the pending
    // analysis (indexed by instruction). The variadic minimum-fixed-arity
    // gate consults this so a truncated join can never fill the missing
    // trailing slots with zeros and silently drop varargs.
    std::vector<bool> pending_lost_at_;
    bool pending_fixed_point_failed_ = false;
    std::map<guest_ea, const IndirectOverride*> overrides_;
    std::vector<IndirectPlan> indirect_plans_;
    std::vector<guest_ea> conflict_slots_;
    // S2c-r2 target resolution state.
    std::vector<TargetResolutionInfo> target_resolutions_;
    std::vector<TargetState> target_states_;  // per-block in-state
    std::vector<Interval> target_written_abs_;  // whole-function abs writes
    bool target_worklist_failed_ = false;
    std::vector<IndirectTailJumpPlan> tail_jump_plans_;
    std::vector<SwitchJumpPlan> switch_plans_;

    std::vector<std::size_t> insn_push_temp_;
    // Local helper entries currently being inline-expanded (recursion guard).
    std::vector<guest_ea> inline_active_;
    std::size_t push_counter_ = 0;
    std::size_t temp_counter_ = 0;
    std::size_t va_args_counter_ = 0;
    bool emit_active_ = false;
    // Function-level frame plan (computed once after frame_check()).
    std::vector<PromotedLocalSlot> promoted_locals_;
    // Static frame layout (EBP-relative, computed once per function).
    // prologue_frame_depth_ is P: the maximum depth below EBP reached by any
    // structural stack instruction across the whole function (prologue,
    // later sub/add esp and structural save-pair pushes). frame_access_extent_
    // is A: the maximum fixed [ebp-d] operand depth. frame_bytes_ is
    // D = round_up_16(max(P, A)); frame_buffer_mode_ is set only for a clean
    // frame_recognized function with at least one fixed [ebp-d] LEA or
    // dynamically indexed [ebp+idx*scale+disp] frame access.
    std::uint64_t prologue_frame_depth_ = 0;
    std::uint64_t frame_access_extent_ = 0;
    std::uint64_t frame_bytes_ = 0;
    std::uint64_t frame_arg_base_ = 0;
    std::uint64_t frame_total_bytes_ = 0;
    struct FuzzyArgBufSlot {
        u32 offset = 0;
        u8 width_bits = 32;
    };
    std::map<u32, FuzzyArgBufSlot> fuzzy_sp_arg_buf_off_;
    struct PackedArgSlot {
        u32 offset = 0;
        u8 width_bits = 32;
    };
    bool packed_args_active_ = false;
    u32 packed_args_base_off_ = 0;
    u32 packed_args_bytes_ = 0;
    std::map<u32, PackedArgSlot> packed_args_slots_;
    std::size_t fuzzy_sp_ebp_setup_idx_ = kNpos;
    bool fuzzy_sp_matched_ = false;
    bool frame_buffer_mode_ = false;
    // Frame image that existed before the unified ESP/EBP resolver widened the
    // eligible set (kept only to preserve its original zero-initialized
    // storage semantics for dyn-alloca frame images).
    bool legacy_frame_buffer_mode_ = false;
    guest_ea dynamic_frame_probe_ea_ = 0;
    bool uses_dyn_alloca_16_ = false;
    std::vector<PendingEntry> pending_;
    // Per write instruction that reactivates caller-cleanup residual slots:
    // number of 32-bit lanes (1 or 2) reinserted into pending_ at that site.
    std::vector<u8> retired_reuse_lanes_;
    // Per Pop instruction: the push_index of the caller-cleanup stack slot it
    // consumes; kNpos when no live direct caller-cleanup call owns it.
    std::vector<std::size_t> caller_cleanup_push_;
    // Per Pop instruction: when the consumed same-block caller-cleanup slot
    // originated from a 32-bit PendingRef::Kind::Phi argument, record its
    // (join block, stack slot) so emission reads `pj_<block>_<slot>` directly.
    struct CallerCleanupPhi {
        std::size_t block = kNpos;
        std::size_t slot = kNpos;
    };
    std::vector<CallerCleanupPhi> caller_cleanup_phi_;
    // Cross-block caller-cleanup slots are pure stack cleanup: their pop target
    // must be dead, and the value is discarded instead of reading a snapshot
    // that may come from a different predecessor.
    std::vector<bool> caller_cleanup_discard_;
    // For each structural `add esp, imm`: whether the adjustment is fully
    // covered by pending + caller-cleanup slots, and how many pending words
    // it consumes before falling through to the cleanup stack.
    std::vector<bool> esp_cleanup_ok_;
    std::vector<std::size_t> esp_pending_take_;
    std::vector<bool> push_needed_;
    std::vector<bool> push_cross_;
    std::vector<bool> is_branch_target_;
    std::vector<FlagEffect> flag_effects_;
    std::vector<ProducerPlan> producer_plans_;
    std::vector<ConsumerPlan> consumer_plans_;
    std::vector<FlagInfo> producer_infos_;
    // Cross-block / branch-target flag merge state.
    std::vector<std::array<std::size_t, 5>> flag_block_out_;
    std::vector<std::vector<FlagPhiEdge>> flag_phi_edges_;
    std::vector<std::string> flag_phi_decls_;
    bool note_fallthrough_ = false;
    std::size_t current_block_ = kNpos;
    // Static x87 stack height (max depth 8, entry depth 0).
    bool x87_has_lowered_ = false;
    bool x87_uses_sw_ = false;
    int x87_declared_depth_ = 0;
    int cur_x87_depth_ = -1;
    std::vector<int> x87_depth_before_;
    std::vector<int> x87_depth_after_;
    std::vector<int> x87_block_in_;
    std::vector<int> x87_block_out_;
};

}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
