// Module 03: structured builder for the output-side C++ syntax model.
//
// The builder only constructs nodes, expressions, variables and signatures;
// it does not decide ABI/route/EH/frame/opcode semantics. It owns the single
// HostValueType -> out::Ty mapping and the guest-parameter -> signature-param
// mapping that the R1 CfgEmitter migration uses.
//
// Failure semantics: functions return false and fill *error on invalid input;
// *out is left untouched on failure and *error is left untouched on success.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "age/contracts/types.h"
#include "codegen/out_model.h"

namespace age::engine::codegen::out {

enum class BuildErrorKind : u8 {
    None,
    UnsupportedType,
    InvalidSignature,
    UnmappedParam,
    MissingBase,
    InvalidVariable,
    InvalidComment,
    InvalidState
};

struct BuilderError {
    BuildErrorKind kind = BuildErrorKind::None;
    std::string detail;
};

// Unique HostValueType -> out::Ty mapping. Unknown enum values fail closed
// and leave *out untouched.
bool ty_from_host_value_type(abi::HostValueType type, Ty* out);

// Lower the structured host signature to an output signature: base-first
// names/order/type spelling preserved, return type mapped, and a Base
// parameter required (missing/duplicate Base or unknown types fail closed).
bool function_signature_from_host(const std::string& function_name,
                                  const abi::HostSignature& host,
                                  FunctionSignature* out,
                                  BuilderError* error);

// Guest ABI parameter index -> FunctionSignature.params index. Matches the
// R1 CfgEmitter rule: prefer the non-Base HostParam whose guest_param_index
// equals guest_index; otherwise fall back to signature index guest_index + 1
// when it exists; otherwise fail closed. *out is untouched on failure.
bool resolve_guest_param_index(const abi::HostSignature& host,
                               std::size_t guest_index, u32* out);

// FunctionSignature.params index of HostParam::Origin::Base; fail closed when
// no Base parameter exists. *out is untouched on failure.
bool resolve_base_param_index(const abi::HostSignature& host, u32* out);

// VarId construction from the HostSignature mapping. Failure leaves *out
// untouched and fills *error (UnmappedParam / MissingBase).
bool param_var_for_guest(const abi::HostSignature& host,
                         std::size_t guest_index, VarId* out,
                         BuilderError* error = nullptr);
bool base_var_for_host(const abi::HostSignature& host, VarId* out,
                       BuilderError* error = nullptr);

// Legacy full header line ("// ...") -> CommentLine body: strips the fixed
// "// " prefix and rejects anything without that exact prefix or containing a
// line terminator. *out is untouched on failure.
bool comment_from_header_line(const std::string& line, CommentLine* out);

// ---- R1 node constructors (no reserved nodes; writer fails closed on
// reserved types/callees/attributes). Helper context is whitelisted:
// helper_call only accepts the value helpers MemRd32/MemRd8 (MemWr32 or any
// unknown helper returns nullptr); helper_call_stmt only accepts MemWr32 with
// exactly three non-null args (anything else returns nullptr). ----
VarId guest_reg_var(u8 gpr);
VarId saved_slot_var(u8 gpr);
VarId local_slot_var(std::int32_t ebp_disp);
VarId flag_var(FlagSlot flag);
VarId temp_var(u32 index);

ExprPtr int_lit(IntFormat format, u32 value);
ExprPtr bool_lit(bool value);
ExprPtr var_expr(VarId var, Ty type = Ty::U32);
ExprPtr group(ExprPtr inner);
ExprPtr unary(UnaryOp op, ExprPtr value);
ExprPtr binary(BinaryOp op, ExprPtr lhs, ExprPtr rhs);
ExprPtr conditional(ExprPtr cond, ExprPtr then_value, ExprPtr else_value);
ExprPtr cast(Ty type, ExprPtr value);
ExprPtr helper_call(HelperId helper, std::vector<ExprPtr> args);
ExprPtr direct_call(std::string symbol, std::vector<ExprPtr> args);

StmtPtr var_decl(VarId var, Ty type, bool is_const, ExprPtr init);
// Void helper call statement: only HelperId::MemWr32 with exactly three
// non-null args; invalid input returns nullptr (no Stmt is constructed).
StmtPtr helper_call_stmt(HelperId helper, std::vector<ExprPtr> args);
StmtPtr assign(VarId lhs, ExprPtr rhs);
StmtPtr return_stmt(ExprPtr value = nullptr);
StmtPtr goto_stmt(guest_ea target_ea);
StmtPtr if_goto(ExprPtr cond, guest_ea target_ea);
StmtPtr block(guest_ea label_ea, std::vector<StmtPtr> body,
              bool emit_label = true, bool emit_braces = true);

// Builder for one output Function. `add_const_temp` appends
// `const u32 tN = <init>;` to the current block (or the function body when no
// block is open) and returns the Temp VarId; numbering is function-wide from
// t0. Blocks are top-level labeled blocks; only one may be open at a time.
class FunctionBuilder {
public:
    FunctionBuilder() = default;

    // On success replaces the builder's Function (symbol/signature; attrs
    // default/empty; body empty). On failure the builder is untouched and
    // *error is filled.
    bool init(const std::string& symbol, const std::string& function_name,
              const abi::HostSignature& host_signature,
              BuilderError* error = nullptr);

    bool initialized() const { return initialized_; }
    Function& function() { return function_; }
    const Function& function() const { return function_; }

    bool add_header_comment(CommentLine comment,
                            BuilderError* error = nullptr);
    // Top-level declarations must be added before any block is opened (and
    // stay rejected after a block closes: once blocks have started, the
    // top-level declaration region is closed).
    bool add_top_level_decl(VarId var, Ty type, bool is_const, ExprPtr init,
                            BuilderError* error = nullptr);
    // Appends to the open block, or to the function body when no block open.
    bool add_stmt(StmtPtr stmt, BuilderError* error = nullptr);
    bool begin_block(guest_ea label_ea, BuilderError* error = nullptr);
    bool end_block(BuilderError* error = nullptr);
    bool add_const_temp(ExprPtr init, VarId* out,
                        BuilderError* error = nullptr);

    bool guest_param_var(std::size_t guest_index, VarId* out,
                         BuilderError* error = nullptr) const;
    bool base_var(VarId* out, BuilderError* error = nullptr) const;

private:
    bool initialized_ = false;
    Function function_;
    abi::HostSignature host_signature_;
    // Non-owning pointer to the BlockStmt Stmt appended to function_.body.
    Stmt* open_block_ = nullptr;
    // True forever after the first begin_block(); top-level declarations are
    // rejected once blocks have started, even after end_block().
    bool blocks_started_ = false;
    u32 next_temp_ = 0;
};

}  // namespace age::engine::codegen::out
