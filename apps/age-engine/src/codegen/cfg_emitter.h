// P4c: shared CFG function emitter.
//
// This is the one CFG emission body shared by the probe-only CFG scopes
// (V3 CFG and the V2 single-ECX frameless CFG scopes). It consumes an
// already-built, already-validated Cfg, the caller-supplied GuestAbi fields,
// the lowered HostSignature and a shared CFG flags-liveness plan. It does not
// decode, classify, read guest bytes, inspect a function EA/name, or accept a
// scope name, ABI name or capability profile.
//
// The caller (a legacy generate_* wrapper) owns:
//   - output-pointer/range/ABI-identity-shape validation, whole-function
//     fact checks, the legacy CFG builder, and the legacy frame/stack-arg/
//     callee-saved closed-table constraints;
//   - legacy flag entry-live diagnostics and all diagnostic form/reason text;
//   - host-signature lowering, function naming/symbol text and the literal
//     legacy definition comments.
// The emitter owns:
//   - basic-block labels, fallthrough blocks and goto/jcc lowering;
//   - CFG flag liveness/materialization for CF/ZF consumers;
//   - guest value-register locals (including register-parameter
//     initialization from the host signature) and callee-saved save slots;
//   - 32/8-bit guest memory EA (base + disp) and read-helper expressions;
//   - value ops (mov/movzx/arithmetic/cmp/test/shifts/inc), zeroing idioms,
//     branch conditions and ret/ret-imm cleanup validation;
//   - declaration/definition assembly from the caller-supplied literal
//     signature, symbol and definition comments.
//
// The accepted instruction set remains each legacy scope's classifier closed
// table; this emitter supports the union of forms already implemented by the
// CFG scopes. All differences between the scopes are provided as structured
// data (GuestAbi/HostSignature/facts/config strings and register lists), never
// by branching on a scope, ABI name, function EA or capability profile.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/cfg.h"
#include "codegen/classify.h"
#include "codegen/leaf_codegen.h"

namespace age::engine::codegen {

// Condition flags the shared CFG emitter materializes from CFG liveness.
inline constexpr FlagsMask kCfgMaterializableFlags = kFlagCf | kFlagZf;

// Backward CF/ZF liveness over a validated CFG. `live_after[i]` is the set
// of CF/ZF bits the successors/next instructions consume before redefining
// (only these bits are materialized at instruction i). `entry_live` is the
// set live at function entry; the wrapper keeps the legacy entry diagnostic.
struct CfgFlagsPlan {
    std::vector<FlagsMask> live_after;
    FlagsMask entry_live = 0;
    // Union of all live-after masks (plus entry-live), the flags declared
    // and materialized by the emitter.
    FlagsMask materialized = 0;
};

CfgFlagsPlan analyze_cfg_flags(const Cfg& cfg);

enum class CfgEmitErrorKind : u8 {
    kNone,
    kStructuralUnsupported,
    kRoleUnsupported,
    kRetImmMismatch,
    kReturnKindUnsupported,
    kCalleeSavedSaveUnsupported,
    kCalleeSavedRestoreUnsupported,
    kMovSourceUnsupported,
    kStackArgUnmapped,
    kOperandNotValueSource,
    kJccConditionUnsupported,
    kMovzxShape,
    kUnknownOp,
};

// Structured failure data. The emitter never builds legacy Diagnostic text;
// the wrapper maps each kind to its own wording/form/order.
struct CfgEmitError {
    CfgEmitErrorKind kind = CfgEmitErrorKind::kNone;
    guest_ea insn_ea = 0;
    std::optional<std::string> mnemonic;
    u32 stack_disp = 0;
    u32 ret_imm = 0;
    u32 abi_ret_imm = 0;
};

// Output-representation data and literal legacy strings. None of these select
// which instructions are accepted; the scope's classifier/facts own that.
struct CfgEmitterConfig {
    // Literal result metadata (the wrapper builds the name/signature from its
    // FunctionEntry and HostSignature).
    std::string symbol;
    std::string declaration;
    std::string signature_text;
    // Full literal comment lines emitted before the signature line.
    std::vector<std::string> header_lines;
    // Guest value-register locals to declare, in declaration order. A local
    // whose guest register is an ABI register parameter is initialized from
    // the matching host parameter; every other local is initialized to 0.
    std::vector<u8> local_registers;
    // Callee-saved save slots available to push/pop, in declaration order.
    // Supplied from the scope's validated facts.
    std::vector<u8> saved_slot_registers;
};

class CfgEmitter {
public:
    // `abi`, `signature`, `cfg` and `flags` must outlive the emitter. The
    // caller has already validated the range/ABI/facts and built the CFG.
    CfgEmitter(const abi::GuestAbi& abi, const abi::HostSignature& signature,
               const Cfg& cfg, const CfgFlagsPlan& flags,
               CfgEmitterConfig config);

    // Emit every block/instruction. On failure *out is untouched and *error
    // is filled; on success *out is replaced.
    bool emit(LeafCodegenResult* out, CfgEmitError* error);

private:
    std::string reg_var(u8 index) const;
    std::string reg_param_arg(u8 index) const;
    bool saved_slot_available(u8 index) const;
    std::optional<std::size_t> param_for_disp(u32 disp) const;
    std::string param_expr(std::size_t index) const;
    std::string ea_expression(const Operand& mem) const;
    std::string new_temp(std::string expression);
    void append_line(std::string line);
    std::string return_expression(CfgEmitErrorKind* failure) const;

    bool emit_insn(const CfgInsn& entry, FlagsMask needed,
                   CfgEmitError* error);
    bool emit_return(const CfgInsn& entry, CfgEmitError* error);
    bool emit_push_callee_saved(const CfgInsn& entry, CfgEmitError* error);
    bool emit_pop_callee_saved(const CfgInsn& entry, CfgEmitError* error);
    bool emit_mov(const CfgInsn& entry, CfgEmitError* error);
    bool emit_movzx(const CfgInsn& entry, CfgEmitError* error);
    bool emit_binary(const CfgInsn& entry, FlagsMask needed,
                     CfgEmitError* error);
    bool emit_shift(const CfgInsn& entry, FlagsMask needed,
                    CfgEmitError* error);
    bool emit_inc(const CfgInsn& entry, FlagsMask needed,
                  CfgEmitError* error);
    bool emit_source_expression(const CfgInsn& entry, const Operand& src,
                                std::string* value_out,
                                CfgEmitError* error);

    const abi::GuestAbi* abi_ = nullptr;
    abi::HostSignature signature_;
    const Cfg* cfg_ = nullptr;
    std::vector<FlagsMask> live_after_;
    FlagsMask materialized_flags_ = 0;
    CfgEmitterConfig config_;
    std::string body_;
    u32 next_temp_ = 0;
};

}  // namespace age::engine::codegen
