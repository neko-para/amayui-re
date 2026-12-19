// Module 03 output-side C++ syntax model (R1: the CfgEmitter subset).
//
// This is an output syntax model only, not an executable IR or a second
// semantic lowering layer. Nodes never store pre-formatted C++ fragments;
// names, literals, precedence/grouping, labels, comments, indentation and
// signature spelling are the writer's job. The model carries no CFG edges,
// GuestAbi, plans, routes or diagnostics.
//
// R1 covers only what the single shared CfgEmitter produces: integer/bool
// literals, variable references, explicit groups, unary/binary/comparison/
// logical expressions, conditionals, casts, helper/direct calls, assignments,
// local declarations, returns, labels/goto/if-goto, blocks and comment lines.
// The general-write slice adds one statement node, HelperCallStmt, for the
// void `age::engine::mem::wr32` store. Helper context is whitelisted by
// context: CallExpr helpers are only the value helpers MemRd32/MemRd8, and
// HelperCallStmt only accepts MemWr32 with exactly three non-null arguments.
// The reserved extension structs at the end (HostCall/Switch/TryCatch/Guard/
// Throw, HostSymbol callee, Ty::Reserved, FunctionAttrs) are type-level
// extension points only: the builder does not construct them and the writer
// fails closed on them.
//
// This header depends only on the C++ standard library and the shared
// contracts (fixed-width/guest EA aliases); it does not include Zydis or any
// classifier/analyzer/codegen header.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::codegen::out {

// R1 type vocabulary. F32/F64 exist only for the HostSignature mapping; the
// R1 body builder does not construct floating-point literals/conversions.
// Reserved is an extension point: builder never constructs it; writer fails
// closed.
enum class Ty : u8 {
    Void,
    Bool,
    U32,
    U64,
    F32,
    F64,
    PtrU8,
    Reserved
};

struct TypeRef {
    Ty ty = Ty::Void;
};

// Integer literal spellings used by CfgEmitter and its literal diagnostics:
//   HexFixed8U32 -> 0x%08xu (e.g. 0x00000008u, 0xfffffff0u)
//   HexU32       -> 0x%xu   (e.g. 0xffu, 0x80u, 0x80000000u, 0xffffff00u)
//   DecU32       -> decimal + "u" (e.g. 0u, 1u)
//   Dec          -> decimal without suffix (e.g. shift counts 31/32)
enum class IntFormat : u8 {
    HexFixed8U32,
    HexU32,
    DecU32,
    Dec
};

struct IntLit {
    std::uint32_t value = 0;
    IntFormat format = IntFormat::HexFixed8U32;
};

struct BoolLit {
    bool value = false;
};

// Variable identity. `VarId::Param.index` and `VarId::Base.index` are indices
// into Function.signature.params (the writer renders the parameter name from
// that position); `VarId::Temp.index` is the temp ordinal (tN); `gpr` is the
// 0..7 EAX..EDI index for GuestReg/SavedSlot; `ebp_disp` is the EBP-relative
// slot displacement for LocalSlot; `flag` selects f_cf/f_zf/f_sf/f_of.
enum class VarKind : u8 {
    Base,
    Param,
    GuestReg,
    SavedSlot,
    LocalSlot,
    Flag,
    Temp
};

enum class FlagSlot : u8 { Cf, Zf, Sf, Of };

struct VarId {
    VarKind kind = VarKind::Temp;
    u8 gpr = 0;
    u32 index = 0;
    FlagSlot flag = FlagSlot::Cf;
    std::int32_t ebp_disp = 0;
};

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct VarExpr {
    VarId var;
};

// Output-side explicit grouping. The writer always prints one pair of
// parentheses around the inner expression (R1 preserves the legacy parens; it
// does not normalize or remove groups).
struct GroupExpr {
    ExprPtr inner;
};

enum class UnaryOp : u8 { Not };

enum class BinaryOp : u8 {
    Add,
    Sub,
    Mul,  // CfgEmitter SIB EA: (index * scale)
    BitAnd,
    BitOr,
    BitXor,
    Shl,
    Shr,
    Lt,
    Eq,
    Ne,
    LogAnd,
    LogOr
};

// Value helpers (MemRd32/MemRd8) are expression helpers. MemWr32 is a void
// statement helper: it is only valid in HelperCallStmt, never in CallExpr.
enum class HelperId : u8 { MemRd32, MemRd8, MemWr32 };

struct UnaryExpr {
    UnaryOp op = UnaryOp::Not;
    ExprPtr value;
};

struct BinaryExpr {
    BinaryOp op = BinaryOp::Add;
    ExprPtr lhs;
    ExprPtr rhs;
};

struct ConditionalExpr {
    ExprPtr cond;
    ExprPtr then_value;
    ExprPtr else_value;
};

struct CastExpr {
    Ty type = Ty::U32;
    ExprPtr value;
};

struct CallExpr {
    enum class Callee : u8 { Helper, DirectSymbol, HostSymbol };
    Callee callee = Callee::Helper;
    HelperId helper = HelperId::MemRd32;
    // DirectSymbol: fully-qualified symbol already validated by the emitter.
    std::string symbol;
    std::vector<ExprPtr> args;
};

struct Expr {
    Ty type = Ty::Void;
    std::optional<guest_ea> source_ea;  // metadata only; never printed
    std::variant<IntLit, BoolLit, VarExpr, GroupExpr, UnaryExpr, BinaryExpr,
                 ConditionalExpr, CastExpr, CallExpr>
        node;
};

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct VarDeclStmt {
    VarId var;
    TypeRef type;
    bool is_const = false;
    std::optional<ExprPtr> init;
};

struct AssignStmt {
    VarId lhs;
    ExprPtr rhs;
};

struct ReturnStmt {
    std::optional<ExprPtr> value;
};

struct GotoStmt {
    guest_ea target_ea = 0;
};

struct IfGotoStmt {
    ExprPtr cond;
    guest_ea target_ea = 0;
};

// One labeled C++ block (`L_<ea8>:\n{\n...\n}\n` for the R1 Cfg layout).
// It carries no CFG successors/edges; indentation and newlines are the
// writer's job.
struct BlockStmt {
    std::optional<guest_ea> label_ea;
    std::vector<StmtPtr> body;
    bool emit_label = true;
    bool emit_braces = true;
};

// ---- Reserved extension points (R1 builder does not construct; writer fails
// closed with UnsupportedNode) ----
struct HostCallStmt {
    std::string symbol;
    std::vector<ExprPtr> args;
};

struct SwitchCase {
    std::uint32_t value = 0;
    bool is_default = false;
    std::vector<StmtPtr> body;
};

struct SwitchStmt {
    ExprPtr selector;
    std::vector<SwitchCase> cases;
};

struct CatchClause {
    std::optional<TypeRef> type;
    std::vector<StmtPtr> body;
};

struct TryCatchStmt {
    std::vector<StmtPtr> try_body;
    std::vector<CatchClause> catches;
};

struct GuardStmt {
    std::vector<StmtPtr> body;
};

struct ThrowStmt {
    ExprPtr value;
};

// Void helper call statement (statement context only). The only accepted
// helper is MemWr32; args are exactly {base, ea, value} (three non-null
// expressions). Value helpers (MemRd32/MemRd8) are expressions, not
// statements. The builder's helper_call_stmt and the writer validate this
// whitelist; invalid nodes fail closed.
struct HelperCallStmt {
    HelperId helper = HelperId::MemWr32;
    std::vector<ExprPtr> args;
};

struct Stmt {
    std::optional<guest_ea> source_ea;  // metadata only; never printed
    std::variant<VarDeclStmt, AssignStmt, ReturnStmt, GotoStmt, IfGotoStmt,
                 BlockStmt, HostCallStmt, SwitchStmt, TryCatchStmt, GuardStmt,
                 ThrowStmt, HelperCallStmt>
        node;
};

// Comment line body only: it excludes the fixed "// " prefix and the line
// terminator. The writer emits "// " + body + "\n".
struct CommentLine {
    std::string body;
};

// Optional metadata; never printed by the R1 writer.
struct SourceAnchor {
    std::optional<guest_ea> ea;
};

struct LineMapEntry {
    u32 line = 0;
    guest_ea ea = 0;
};

struct ParamDecl {
    TypeRef type;
    std::string name;
};

struct FunctionSignature {
    TypeRef ret;
    std::string name;
    std::vector<ParamDecl> params;
};

// Reserved attribute fields: R1 keeps them default/empty; the writer fails
// closed if either is set (R1 emits no function attributes).
struct FunctionAttrs {
    bool is_noexcept = false;
    bool is_noreturn = false;
};

struct Function {
    // Fully-qualified host symbol (result metadata; not part of the text).
    std::string symbol;
    // Short function name + return/parameter spelling.
    FunctionSignature signature;
    FunctionAttrs attrs;
    std::vector<CommentLine> header_comments;
    // Top-level declarations first, then BlockStmt in emission order.
    std::vector<StmtPtr> body;
    // Optional metadata; R1 writer does not print EA anchors.
    std::vector<SourceAnchor> anchors;
};

}  // namespace age::engine::codegen::out
