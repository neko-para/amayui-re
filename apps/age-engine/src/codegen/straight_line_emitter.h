// P4a/P4b: shared straight-line (non-CFG) function emitter.
//
// This is the one emission body shared by the V1 leaf, V2 simple/memory and
// the remaining V2 straight-line probe scopes (flag, I64, shift, FP, write,
// write-read, thiscall). It consumes already-decoded, already-classified
// instruction facts one at a time (so the caller's decode/classify
// diagnostics keep their single-pass order), the caller-supplied GuestAbi
// fields in FunctionEntry, and the lowered HostSignature. It does not decode,
// classify, read guest bytes, inspect a function EA/name, or accept a scope
// name, ABI name or capability profile.
//
// The caller (a legacy generate_* wrapper) owns:
//   - output-pointer/range/ABI-identity-shape validation and host-signature
//     lowering (shared P1/P2c helpers);
//   - decoding and the scope's existing closed-table classifier;
//   - legacy whole-function/facts policy checks and flag liveness entry checks;
//   - mapping the structured errors below to its legacy Diagnostic text.
// The emitter owns:
//   - SSA value numbering in the u32 guest value domain;
//   - the guest value representation (immutable SSA temporaries or named
//     mutable local registers) and the matching local declarations;
//   - 32-bit GPR read/write rules (frame registers, writable set, undefined,
//     restored-callee-saved frozen registers);
//   - stack-argument -> GuestAbi parameter mapping, host parameter names and
//     the FP arg-slot local model;
//   - 32/8-bit guest memory reads, 32-bit guest memory stores and u32 wrapping
//     EA arithmetic;
//   - zeroing idioms, div with the EDX-zero proof, helper calls;
//   - CF/ZF/SF/OF liveness/materialization for straight-line flag consumers,
//     I64 (EDX:EAX) / ST0 (double) / EAX returns, cleanup ret_imm;
//   - callee-saved save/restore locals, this-pointer initialization;
//   - whole-function sequencing of the structural body facts (frame/return),
//     EAX-before-ret, ret_imm == cleanup.ret_imm_bytes and "range ends at ret";
//   - declaration/definition assembly and the read-helper comment list.
//
// A scope difference that is only about which instructions are accepted stays
// in that scope's classifier; the emitter supports the union of the
// straight-line forms already implemented. The remaining structured body fact
// is the frame contract (None: structural forms are metadata in any order;
// StandardEbp: push ebp / mov ebp,esp / ... / pop ebp / ret ordering). It is
// data, not a capability gate or ABI selector.
//
// The explicit output-representation data are the value storage spelling
// (immutable SSA temporaries vs named mutable register locals), the extra
// literal header comment lines, the return-check order and the set of flags
// that liveness proved live. They describe how the same shared semantics are
// rendered; they never select which instructions are accepted.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/classify.h"
#include "codegen/emit_util.h"
#include "codegen/ir.h"
#include "codegen/leaf_codegen.h"

namespace age::engine::codegen {

enum class StraightLineFrame : u8 {
    // Structural forms are skipped as metadata (V1 leaf).
    None,
    // Standard EBP frame ordering is required (V2 scopes).
    StandardEbp,
};

enum class StraightLineValueStorage : u8 {
    // Each guest value is an immutable `const u32 vN = ...;` temporary.
    ImmutableSsa,
    // Guest GPRs are named mutable locals (r_eax/r_ecx/r_edx/...).
    NamedRegisters,
};

enum class StraightLineReturnCheckOrder : u8 {
    // Legacy V1/V2 simple-frame order: value, cleanup/ret_imm, trailing bytes.
    ValueThenCleanup,
    // Legacy flag/I64/shift/FP/write/write-read/thiscall order: cleanup/ret_imm
    // first, then the return registers.
    CleanupThenValue,
};

// Literal text data for the `// guest fn <EA><comment>` line. No scope name
// is used for branching: the wrapper supplies the exact legacy annotation and
// the emitter only inserts the read-helper list that its own emission used.
struct StraightLineDefinitionComment {
    // Empty means the bare "// guest fn <EA>" header.
    std::string before_read_helpers;
    std::string after_read_helpers;
    bool include_read_helpers = false;
    // Literal full comment lines emitted after the main guest-fn line.
    std::vector<std::string> header_lines;
};

// One decoded + classified instruction of the straight line.
struct StraightLineInsn {
    DecodedInsn insn;
    InsnFacts facts;
    // Flags live after this instruction, from the shared liveness helper.
    // Zero for scopes with no flag consumer.
    FlagsMask live_flags_after = 0;
};

// Structured emitter configuration: output representation and planned flag
// materialization. All fields are shared representation/semantic data, never a
// scope/ABI selector.
struct StraightLineEmitterConfig {
    StraightLineFrame frame = StraightLineFrame::None;
    StraightLineDefinitionComment comment;
    StraightLineValueStorage storage = StraightLineValueStorage::ImmutableSsa;
    StraightLineReturnCheckOrder return_check_order =
        StraightLineReturnCheckOrder::ValueThenCleanup;
    // Flags that the shared liveness analysis proved live (materialized).
    FlagsMask materialized_flags = 0;
};

// Shared backward flag liveness over a whole straight-line instruction list.
struct StraightLineFlagsPlan {
    std::vector<FlagsMask> live_after;
    // Flags still live at function entry (before the first instruction).
    FlagsMask entry_live = 0;
    // Union of all live-after masks: the flags that can be materialized.
    FlagsMask materialized = 0;
};

// Backward liveness over the materializable flags (CF/ZF/SF/OF). The caller
// keeps the legacy "consumed before definition" diagnostic wording.
StraightLineFlagsPlan analyze_straight_line_flags(
    std::span<const StraightLineInsn> insns);

enum class StraightLineErrorKind : u8 {
    kNone,
    kStructuralUnsupported,
    kRoleUnsupported,
    kReturnValueUndefined,
    kRetImmMismatch,
    kTrailingBytes,
    kNoReturn,
    kFramePushNotFirst,
    kFrameSetBaseOutOfOrder,
    kFramePopOutOfOrder,
    kFrameRetWithoutPop,
    kFramePrologueMissing,
    kFrameInstructionAfterEpilogue,
    kReadSourceNotGpr,
    kReadRegisterIndexInvalid,
    kReadFrameRegister,
    kReadFrozenGpr,
    kReadUndefinedGpr,
    kReadRegisterUnavailable,
    kWriteDestinationNotGpr,
    kWriteRegisterRestriction,
    kWriteRegisterUnavailable,
    kMovArity,
    kMovSourceUnsupported,
    kMovMemorySourceUnsupported,
    kArithmeticArity,
    kArithmeticSourceUnsupported,
    kStackArgUnmapped,
    kDivStackArgUnmapped,
    kMemoryReadUnsupported32,
    kMemoryReadUnsupported8,
    kMovzxArity,
    kMovzxShape,
    kDivOperandShape,
    kDivDivisorNotStackArg,
    kDivOperandUndefined,
    kDivEdxNotZero,
    kUnknownOp,
    kMemoryStoreShape,
    kArgSlotWriteShape,
    kArgSlotWriteNotModeled,
    kOperandNotValueSource,
    kLeaSourceUnsupported,
    kSbbSourceUnsupported,
    kSbbFlagNotLive,
    kFpFldShape,
    kCalleeSavedSaveUnsupported,
    kCalleeSavedRestoreUnsupported,
    kCmpTestArity,
};

// Structured failure data. The emitter never builds legacy Diagnostic text;
// the wrapper maps each kind (and the data below) to its own wording/order.
struct StraightLineEmitError {
    StraightLineErrorKind kind = StraightLineErrorKind::kNone;
    guest_ea insn_ea = 0;
    std::optional<std::string> mnemonic;
    u8 gpr = 0;
    u32 stack_disp = 0;
    u32 ret_imm = 0;
    u32 abi_ret_imm = 0;
    guest_ea trailing_ea = 0;
    u32 trailing_bytes = 0;
};

class StraightLineEmitter {
public:
    // `entry` (its GuestAbi and function EA/module) and `signature` must
    // outlive the emitter. `code_size` is the NormalBody byte length already
    // validated by the caller; the emitter uses it only to require that the
    // return is the final instruction.
    StraightLineEmitter(const abi::FunctionEntry& entry,
                        const abi::HostSignature& signature,
                        std::size_t code_size,
                        StraightLineEmitterConfig config);

    // Process one decoded+classified instruction. Returns false with *error
    // filled on the first failure; *out of finish() is untouched. A ret ends
    // the function (done() becomes true).
    bool emit(const StraightLineInsn& insn, StraightLineEmitError* error);

    bool done() const noexcept { return done_; }

    // Finalize after the caller's loop: succeeds only if a ret was emitted.
    // Otherwise fails with kNoReturn and leaves *out untouched.
    bool finish(LeafCodegenResult* out, StraightLineEmitError* error);

private:
    bool named_registers() const noexcept {
        return config_.storage == StraightLineValueStorage::NamedRegisters;
    }
    std::string reg_var(u8 index) const;
    std::string emit_value(std::string expression);
    std::string materialize_value(std::string expression);
    bool assign_reg(u8 index, const std::string& expression,
                    const DecodedInsn& insn, StraightLineEmitError* error);
    bool mark_reg_written(u8 index, const DecodedInsn& insn,
                          StraightLineEmitError* error);
    bool check_write_allowed(u8 index, const DecodedInsn& insn,
                             StraightLineEmitError* error) const;
    bool begin_value_dst(const Operand& operand, u8* index_out,
                         const DecodedInsn& insn,
                         StraightLineEmitError* error) const;
    bool read_gpr_value(u8 index, std::string* value_out,
                        const DecodedInsn& insn,
                        StraightLineEmitError* error) const;
    bool read_value_reg(const Operand& operand, std::string* value_out,
                        const DecodedInsn& insn,
                        StraightLineEmitError* error) const;
    bool read_operand_expr(const Operand& operand, std::string* value_out,
                           const DecodedInsn& insn,
                           StraightLineEmitError* error);
    bool read_memory_expr(const Operand& operand, bool byte,
                          std::string* value_out, const DecodedInsn& insn,
                          StraightLineEmitError* error);
    bool stack_arg_value(u32 disp, std::string* value_out,
                         const DecodedInsn& insn,
                         StraightLineEmitError* error) const;
    std::optional<std::size_t> param_for_disp(u32 disp) const;
    std::string param_expr(std::size_t index) const;
    std::string read_helpers_text() const;

    bool emit_impl(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_return(const StraightLineInsn& item,
                     StraightLineEmitError* error);
    bool emit_mov(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_mov_memory_destination(const StraightLineInsn& item,
                                     StraightLineEmitError* error);
    bool emit_movzx(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_arithmetic(const StraightLineInsn& item, const char* op,
                         StraightLineEmitError* error);
    bool emit_div(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_shift(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_shld(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_cdq(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_cmp_test(const StraightLineInsn& item,
                       StraightLineEmitError* error);
    bool emit_sbb(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_neg(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_lea(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_fld(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_push_callee_saved(const StraightLineInsn& item,
                                StraightLineEmitError* error);
    bool emit_pop_callee_saved(const StraightLineInsn& item,
                               StraightLineEmitError* error);

    const abi::FunctionEntry* entry_ = nullptr;
    abi::HostSignature signature_;
    std::size_t code_size_ = 0;
    StraightLineEmitterConfig config_;
    std::string fn_name_;
    std::string symbol_;
    std::string signature_text_;
    std::string declaration_;
    std::array<std::optional<std::string>, detail::kGprCount> regs_;
    std::array<bool, detail::kGprCount> defined_{};
    std::array<bool, detail::kGprCount> known_zero_{};
    std::array<bool, detail::kGprCount> frozen_{};
    std::array<bool, detail::kGprCount> saved_slots_{};
    std::array<bool, detail::kGprCount> local_registers_{};
    bool arg_slot_locals_ = false;
    std::optional<u8> this_reg_;
    std::string this_arg_;
    std::vector<std::string> body_lines_;
    u32 next_value_ = 0;
    std::size_t offset_ = 0;
    bool used_rd32_ = false;
    bool used_rd8_ = false;
    bool saw_push_ebp_ = false;
    bool saw_frame_base_ = false;
    bool in_epilogue_ = false;
    bool done_ = false;
    LeafCodegenResult result_;
};

}  // namespace age::engine::codegen
