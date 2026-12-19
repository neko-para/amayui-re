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
//   - construction of the output-side out::Function (statements, expressions,
//     declarations and structured comment bodies) rendered by the single
//     out::writer; the caller supplies structured symbol/function_name/header
//     comments, never pre-formatted declaration/signature strings.
//
// The accepted instruction set remains each legacy scope's classifier closed
// table; this emitter supports the union of forms already implemented by the
// CFG scopes. All differences between the scopes are provided as structured
// data (GuestAbi/HostSignature/facts/config and register lists), never by
// branching on a scope, ABI name, function EA or capability profile.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/call_facts.h"
#include "codegen/cfg.h"
#include "codegen/classify.h"
#include "codegen/leaf_codegen.h"
#include "codegen/out_builder.h"
#include "codegen/out_model.h"

namespace age::engine::codegen {

// Condition flags the shared CFG emitter materializes from CFG liveness. The
// P5 generic body table adds SF/OF; the older scopes only read CF/ZF, so their
// liveness plans stay exactly CF/ZF and their generated text is unchanged.
inline constexpr FlagsMask kCfgMaterializableFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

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
    // 03-S2a-2 direct-call emission failures. Added at the end so the legacy
    // wrappers' existing cases/defaults and generated text are unchanged when
    // config.calls is empty.
    kCallPlanMissing,          // no CfgCallEmit for this CallDirect call_ea,
                               // or its symbol is not fully qualified
    kCallArgUnsupported,       // call argument source/register not available
    kCallReturnRegisterMissing, // r_eax is not a configured local register
    // Defensive internal failure in the output-model builder/writer. Validated
    // CfgEmitter inputs never reach this; the legacy error kinds above and
    // their wrapper mappings are unchanged.
    kInternalWriterFailure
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

// One host-local EBP-relative slot (negative displacement). Locals stay host
// u32 locals; no guest stack access is emitted. This is the same shared
// semantic data for every CFG function, not a scope/capability selector.
struct CfgLocalSlot {
    std::int32_t ebp_disp = 0;
    u8 width_bits = 32;
};

// One typed host call to emit at a CallDirect site. The caller (the 03-S2a-2
// generator) has already resolved the target FunctionEntry, validated its
// per-entry ABI and mapped the adjacent push arguments positionally
// (args[0] = last push = target stack_off 0). `symbol` must be fully
// qualified ("age::engine::generated::lift_fn_<module>_<ea8>"); it is
// emitted verbatim as the callee. The guest argument pushes and the immediate
// `add esp` cleanup are metadata only and produce no host code.
struct CfgCallEmit {
    guest_ea call_ea = 0;
    std::string symbol;
    std::vector<CallArgSource> args;
};

// Structured output data. None of these select which instructions are
// accepted; the scope's classifier/facts own that. The declaration/definition
// text is rendered by the single writer from the structured HostSignature and
// function_name; this config carries no pre-formatted C++ signature/comment
// strings.
struct CfgEmitterConfig {
    // Fully-qualified host symbol (result metadata and Function.symbol).
    std::string symbol;
    // Short function name (e.g. lift_fn_1_00401000) used to build the
    // structured FunctionSignature from the emitter's HostSignature.
    std::string function_name;
    // Structured header comment bodies (without the fixed "// " prefix); the
    // writer emits "// " + body + "\n" before the signature.
    std::vector<out::CommentLine> header_comments;
    // Guest value-register locals to declare, in declaration order. A local
    // whose guest register is an ABI register parameter is initialized from
    // the matching host parameter; every other local is initialized to 0.
    std::vector<u8> local_registers;
    // Callee-saved save slots available to push/pop, in declaration order.
    // Supplied from the scope's validated facts.
    std::vector<u8> saved_slot_registers;
    // Host-local EBP-relative slots, in declaration order.
    std::vector<CfgLocalSlot> local_slots;
    // Direct-call emission plans, keyed by CallDirect call_ea. Empty for every
    // legacy scope (old generated text is unchanged).
    std::vector<CfgCallEmit> calls;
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
    std::optional<out::VarId> reg_param_var(u8 index) const;
    bool saved_slot_available(u8 index) const;
    std::optional<std::size_t> param_for_disp(u32 disp) const;
    bool param_expr(std::size_t index, out::ExprPtr* out,
                    CfgEmitError* error) const;
    out::ExprPtr ea_expression(const Operand& mem) const;
    bool base_expr(out::ExprPtr* out, CfgEmitError* error) const;
    bool append(out::StmtPtr stmt, CfgEmitError* error);
    bool new_temp(out::ExprPtr expression, out::VarId* out,
                  CfgEmitError* error);
    bool return_expression(out::ExprPtr* out, CfgEmitErrorKind* failure) const;
    bool local_register_available(u8 index) const;
    bool emit_call(const CfgInsn& entry, CfgEmitError* error);

    // P5 shared subregister/host-local helpers.
    bool reg8_parts(const Reg& reg, u8* parent, u8* byte_offset) const;
    out::ExprPtr reg8_read_expr(const Reg& reg) const;
    bool append_reg8_write(const Reg& reg, out::ExprPtr value,
                           CfgEmitError* error);
    std::optional<std::size_t> local_for_disp(std::int32_t disp) const;
    out::ExprPtr local_read_expr(std::int32_t disp, u8 width_bits) const;
    bool append_local_write(std::int32_t disp, u8 width_bits,
                            out::ExprPtr value, CfgEmitError* error);
    bool is_local_mem(const Operand& operand, std::int32_t* disp) const;
    bool is_general_mem_read(const Operand& operand) const;

    bool emit_insn(const CfgInsn& entry, FlagsMask needed,
                   CfgEmitError* error);
    bool emit_return(const CfgInsn& entry, CfgEmitError* error);
    bool emit_push_callee_saved(const CfgInsn& entry, CfgEmitError* error);
    bool emit_pop_callee_saved(const CfgInsn& entry, CfgEmitError* error);
    bool emit_mov(const CfgInsn& entry, CfgEmitError* error);
    bool emit_movzx(const CfgInsn& entry, CfgEmitError* error);
    bool emit_binary(const CfgInsn& entry, FlagsMask needed,
                     CfgEmitError* error);
    bool emit_sbb(const CfgInsn& entry, FlagsMask needed,
                  CfgEmitError* error);
    bool emit_shift(const CfgInsn& entry, FlagsMask needed,
                    CfgEmitError* error);
    bool emit_inc(const CfgInsn& entry, FlagsMask needed,
                  CfgEmitError* error);
    bool emit_source_expression(const CfgInsn& entry, const Operand& src,
                                out::ExprPtr* value_out,
                                CfgEmitError* error);

    const abi::GuestAbi* abi_ = nullptr;
    abi::HostSignature signature_;
    const Cfg* cfg_ = nullptr;
    std::vector<FlagsMask> live_after_;
    FlagsMask materialized_flags_ = 0;
    CfgEmitterConfig config_;
    out::FunctionBuilder builder_;
};

}  // namespace age::engine::codegen
