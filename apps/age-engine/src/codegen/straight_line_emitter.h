// P4a: shared straight-line (non-CFG) function emitter.
//
// This is the one emission body shared by the V1 leaf and V2 simple/memory
// straight-line probe scopes. It consumes already-decoded, already-classified
// instruction facts one at a time (so the caller's decode/classify diagnostics
// keep their single-pass order), the caller-supplied GuestAbi fields in
// FunctionEntry, and the lowered HostSignature. It does not decode,
// classify, read guest bytes, inspect a function EA/name, or accept a scope
// name, ABI name or capability profile.
//
// The caller (a legacy generate_* wrapper) owns:
//   - output-pointer/range/ABI-identity-shape validation and host-signature
//     lowering (shared P1/P2c helpers);
//   - decoding and the scope's existing closed-table classifier;
//   - mapping the structured errors below to its legacy Diagnostic text.
// The emitter owns:
//   - SSA value numbering in the u32 guest value domain;
//   - 32-bit GPR read/write rules (frame registers, writable set, undefined);
//   - stack-argument -> GuestAbi parameter mapping and host parameter names;
//   - 32/8-bit guest memory reads and u32 wrapping EA arithmetic;
//   - zeroing idioms, div with the EDX-zero proof, and helper calls;
//   - whole-function sequencing of the structural body facts (frame/return),
//     EAX-before-ret, ret_imm == cleanup.ret_imm_bytes and "range ends at ret";
//   - declaration/definition assembly and the read-helper comment list.
//
// A scope difference that is only about which instructions are accepted stays
// in that scope's classifier; the emitter supports the union of the
// straight-line forms already implemented. The remaining structured body fact
// is the frame contract (None: structural forms are metadata in any order;
// StandardEbp: push ebp / mov ebp,esp / pop ebp / ret ordering). It is data,
// not a capability gate or ABI selector.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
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
    // Standard EBP frame ordering is required (V2 simple/memory).
    StandardEbp,
};

// Literal text data for the `// guest fn <EA><comment>` line. No scope name
// is used for branching: the wrapper supplies the exact legacy annotation and
// the emitter only inserts the read-helper list that its own emission used.
struct StraightLineDefinitionComment {
    // Empty means the bare "// guest fn <EA>" header.
    std::string before_read_helpers;
    std::string after_read_helpers;
    bool include_read_helpers = false;
};

// One decoded + classified instruction of the straight line.
struct StraightLineInsn {
    DecodedInsn insn;
    InsnFacts facts;
};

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
    kReadUndefinedGpr,
    kWriteDestinationNotGpr,
    kWriteRegisterRestriction,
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
                        std::size_t code_size, StraightLineFrame frame,
                        StraightLineDefinitionComment comment);

    // Process one decoded+classified instruction. Returns false with *error
    // filled on the first failure; *out of finish() is untouched. A ret ends
    // the function (done() becomes true).
    bool emit(const StraightLineInsn& insn, StraightLineEmitError* error);

    bool done() const noexcept { return done_; }

    // Finalize after the caller's loop: succeeds only if a ret was emitted.
    // Otherwise fails with kNoReturn and leaves *out untouched.
    bool finish(LeafCodegenResult* out, StraightLineEmitError* error);

private:
    bool emit_impl(const StraightLineInsn& item, StraightLineEmitError* error);
    bool emit_return(const StraightLineInsn& item,
                     StraightLineEmitError* error);
    bool emit_mov(const StraightLineInsn& item,
                  StraightLineEmitError* error);
    bool emit_movzx(const StraightLineInsn& item,
                    StraightLineEmitError* error);
    bool emit_arithmetic(const StraightLineInsn& item, const char* op,
                         StraightLineEmitError* error);
    bool emit_div(const StraightLineInsn& item, StraightLineEmitError* error);

    std::string emit_value(std::string expression);
    std::optional<std::size_t> param_for_disp(u32 disp) const;
    std::string param_expr(std::size_t index) const;
    bool read_value_reg(const Operand& operand, std::string* value_out,
                        const DecodedInsn& insn,
                        StraightLineEmitError* error) const;
    bool read_gpr_value(u8 index, std::string* value_out,
                        const DecodedInsn& insn,
                        StraightLineEmitError* error) const;
    bool require_value_dst(const Operand& operand, u8* index_out,
                           const DecodedInsn& insn,
                           StraightLineEmitError* error) const;
    bool read_memory_u32(const Operand& operand, std::string* value_out,
                         const DecodedInsn& insn,
                         StraightLineEmitError* error);
    bool read_memory_u8(const Operand& operand, std::string* value_out,
                        const DecodedInsn& insn, StraightLineEmitError* error);
    std::string read_helpers_text() const;

    const abi::FunctionEntry* entry_ = nullptr;
    abi::HostSignature signature_;
    std::size_t code_size_ = 0;
    StraightLineFrame frame_ = StraightLineFrame::None;
    StraightLineDefinitionComment comment_;
    std::string fn_name_;
    std::string symbol_;
    std::string signature_text_;
    std::string declaration_;
    std::array<std::optional<std::string>, detail::kGprCount> regs_;
    std::array<bool, detail::kGprCount> known_zero_{};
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
