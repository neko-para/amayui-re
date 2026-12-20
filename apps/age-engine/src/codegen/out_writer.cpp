// Module 03: single writer for the output-side C++ syntax model.
#include "codegen/out_writer.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace age::engine::codegen::out {
namespace {

constexpr int kPrecConditional = 20;
constexpr int kPrecLogOr = 30;
constexpr int kPrecLogAnd = 31;
constexpr int kPrecBitOr = 32;
constexpr int kPrecBitXor = 33;
constexpr int kPrecBitAnd = 34;
constexpr int kPrecEq = 35;
constexpr int kPrecLt = 36;
constexpr int kPrecShift = 37;
constexpr int kPrecAdd = 38;
constexpr int kPrecMul = 39;
constexpr int kPrecUnary = 50;
constexpr int kPrecPrimary = 60;

bool fail(WriterError* error, WriteErrorKind kind, std::string detail) {
    if (error != nullptr) {
        error->kind = kind;
        error->detail = std::move(detail);
    }
    return false;
}

bool ty_text(Ty ty, const char** out) {
    switch (ty) {
        case Ty::Void: *out = "void"; return true;
        case Ty::Bool: *out = "bool"; return true;
        case Ty::U32: *out = "u32"; return true;
        case Ty::U64: *out = "u64"; return true;
        case Ty::F32: *out = "float"; return true;
        case Ty::F64: *out = "double"; return true;
        case Ty::PtrU8: *out = "std::uint8_t*"; return true;
        case Ty::Reserved: return false;
    }
    return false;
}

void append_indent(std::string* out, int level) {
    if (level > 0) {
        out->append(static_cast<std::size_t>(level) * 4u, ' ');
    }
}

std::string label_name(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "L_%08x",
                  static_cast<unsigned>(ea));
    return buffer;
}

std::string format_int_lit(const IntLit& lit) {
    switch (lit.format) {
        case IntFormat::HexFixed8U32: {
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "0x%08xu",
                          static_cast<unsigned>(lit.value));
            return buffer;
        }
        case IntFormat::HexU32: {
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "0x%xu",
                          static_cast<unsigned>(lit.value));
            return buffer;
        }
        case IntFormat::DecU32:
            return std::to_string(lit.value) + "u";
        case IntFormat::Dec:
            return std::to_string(lit.value);
    }
    return {};
}

const char* binary_op_text(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add: return "+";
        case BinaryOp::Sub: return "-";
        case BinaryOp::Mul: return "*";
        case BinaryOp::BitAnd: return "&";
        case BinaryOp::BitOr: return "|";
        case BinaryOp::BitXor: return "^";
        case BinaryOp::Shl: return "<<";
        case BinaryOp::Shr: return ">>";
        case BinaryOp::Lt: return "<";
        case BinaryOp::Eq: return "==";
        case BinaryOp::Ne: return "!=";
        case BinaryOp::LogAnd: return "&&";
        case BinaryOp::LogOr: return "||";
    }
    return nullptr;
}

int binary_precedence(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add:
        case BinaryOp::Sub: return kPrecAdd;
        case BinaryOp::Mul: return kPrecMul;
        case BinaryOp::Shl:
        case BinaryOp::Shr: return kPrecShift;
        case BinaryOp::Lt: return kPrecLt;
        case BinaryOp::Eq:
        case BinaryOp::Ne: return kPrecEq;
        case BinaryOp::BitAnd: return kPrecBitAnd;
        case BinaryOp::BitXor: return kPrecBitXor;
        case BinaryOp::BitOr: return kPrecBitOr;
        case BinaryOp::LogAnd: return kPrecLogAnd;
        case BinaryOp::LogOr: return kPrecLogOr;
    }
    return -1;
}

int operator_precedence(UnaryOp op) {
    switch (op) {
        case UnaryOp::Not: return kPrecUnary;
    }
    return -1;
}

int expr_precedence(const Expr& expr) {
    return std::visit(
        [](const auto& node) -> int {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, IntLit> ||
                          std::is_same_v<T, BoolLit> ||
                          std::is_same_v<T, VarExpr> ||
                          std::is_same_v<T, GroupExpr> ||
                          std::is_same_v<T, CallExpr>) {
                return kPrecPrimary;
            } else if constexpr (std::is_same_v<T, UnaryExpr>) {
                return operator_precedence(node.op);
            } else if constexpr (std::is_same_v<T, BinaryExpr>) {
                return binary_precedence(node.op);
            } else if constexpr (std::is_same_v<T, ConditionalExpr>) {
                return kPrecConditional;
            } else {
                return kPrecUnary;  // CastExpr
            }
        },
        expr.node);
}

bool var_name(const VarId& var, const FunctionSignature& signature,
              std::string* out, WriterError* error) {
    static constexpr const char* kGprNames[8] = {
        "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    };
    switch (var.kind) {
        case VarKind::Base:
        case VarKind::Param: {
            if (var.index >= signature.params.size()) {
                return fail(error, WriteErrorKind::InvalidVar,
                            "parameter index out of range");
            }
            const std::string& name = signature.params[var.index].name;
            if (name.empty()) {
                return fail(error, WriteErrorKind::InvalidVar,
                            "empty parameter name");
            }
            *out = name;
            return true;
        }
        case VarKind::GuestReg:
        case VarKind::SavedSlot: {
            if (var.gpr >= 8) {
                return fail(error, WriteErrorKind::InvalidVar,
                            "GPR index out of range");
            }
            *out = std::string(var.kind == VarKind::GuestReg ? "r_" : "saved_") +
                   kGprNames[var.gpr];
            return true;
        }
        case VarKind::LocalSlot: {
            const std::int64_t value = var.ebp_disp;
            const std::int64_t magnitude = value < 0 ? -value : value;
            *out = std::string("local_") + (value < 0 ? "m" : "p") +
                   std::to_string(magnitude);
            return true;
        }
        case VarKind::Flag:
            switch (var.flag) {
                case FlagSlot::Cf: *out = "f_cf"; return true;
                case FlagSlot::Zf: *out = "f_zf"; return true;
                case FlagSlot::Sf: *out = "f_sf"; return true;
                case FlagSlot::Of: *out = "f_of"; return true;
            }
            return fail(error, WriteErrorKind::InvalidVar, "unknown flag slot");
        case VarKind::Temp:
            *out = "t" + std::to_string(var.index);
            return true;
    }
    return fail(error, WriteErrorKind::InvalidVar, "unknown variable kind");
}

bool render_expr(const Expr& expr, const FunctionSignature& signature,
                 std::string* out, WriterError* error);

bool render_operand(const Expr& child, int parent_precedence, bool is_right,
                    const FunctionSignature& signature, std::string* out,
                    WriterError* error) {
    const int child_precedence = expr_precedence(child);
    if (child_precedence < 0) {
        return fail(error, WriteErrorKind::UnsupportedNode,
                    "unsupported expression operator");
    }
    const bool is_binary = std::holds_alternative<BinaryExpr>(child.node);
    const bool needs_parens =
        child_precedence < parent_precedence ||
        (is_right && is_binary && child_precedence == parent_precedence);
    if (needs_parens) {
        *out += "(";
    }
    if (!render_expr(child, signature, out, error)) {
        return false;
    }
    if (needs_parens) {
        *out += ")";
    }
    return true;
}

bool render_expr(const Expr& expr, const FunctionSignature& signature,
                 std::string* out, WriterError* error) {
    if (expr.node.valueless_by_exception()) {
        return fail(error, WriteErrorKind::UnsupportedNode,
                    "empty expression node");
    }
    const bool ok = std::visit(
        [&](const auto& node) -> bool {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, IntLit>) {
                const std::string text = format_int_lit(node);
                if (text.empty()) {
                    return fail(error, WriteErrorKind::UnsupportedNode,
                                "unsupported integer literal format");
                }
                *out += text;
                return true;
            } else if constexpr (std::is_same_v<T, BoolLit>) {
                *out += node.value ? "true" : "false";
                return true;
            } else if constexpr (std::is_same_v<T, VarExpr>) {
                std::string name;
                if (!var_name(node.var, signature, &name, error)) {
                    return false;
                }
                *out += name;
                return true;
            } else if constexpr (std::is_same_v<T, GroupExpr>) {
                if (!node.inner) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null grouped expression");
                }
                *out += "(";
                if (!render_expr(*node.inner, signature, out, error)) {
                    return false;
                }
                *out += ")";
                return true;
            } else if constexpr (std::is_same_v<T, UnaryExpr>) {
                if (operator_precedence(node.op) < 0) {
                    return fail(error, WriteErrorKind::UnsupportedNode,
                                "unsupported unary operator");
                }
                if (!node.value) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null unary operand");
                }
                *out += "!";
                return render_operand(*node.value, kPrecUnary, false, signature,
                                      out, error);
            } else if constexpr (std::is_same_v<T, BinaryExpr>) {
                const char* op_text = binary_op_text(node.op);
                const int precedence = binary_precedence(node.op);
                if (op_text == nullptr || precedence < 0) {
                    return fail(error, WriteErrorKind::UnsupportedNode,
                                "unsupported binary operator");
                }
                if (!node.lhs || !node.rhs) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null binary operand");
                }
                if (!render_operand(*node.lhs, precedence, false, signature, out,
                                    error)) {
                    return false;
                }
                *out += " ";
                *out += op_text;
                *out += " ";
                return render_operand(*node.rhs, precedence, true, signature, out,
                                      error);
            } else if constexpr (std::is_same_v<T, ConditionalExpr>) {
                if (!node.cond || !node.then_value || !node.else_value) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null conditional operand");
                }
                if (!render_operand(*node.cond, kPrecConditional + 1, false,
                                    signature, out, error)) {
                    return false;
                }
                *out += " ? ";
                if (!render_operand(*node.then_value, kPrecConditional + 1, false,
                                    signature, out, error)) {
                    return false;
                }
                *out += " : ";
                return render_operand(*node.else_value, kPrecConditional + 1,
                                      false, signature, out, error);
            } else if constexpr (std::is_same_v<T, CastExpr>) {
                const char* type_text = nullptr;
                if (!ty_text(node.type, &type_text)) {
                    return fail(error, WriteErrorKind::UnsupportedType,
                                "unsupported cast type");
                }
                if (!node.value) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null cast operand");
                }
                *out += "static_cast<";
                *out += type_text;
                *out += ">(";
                if (!render_expr(*node.value, signature, out, error)) {
                    return false;
                }
                *out += ")";
                return true;
            } else if constexpr (std::is_same_v<T, CallExpr>) {
                std::string callee;
                switch (node.callee) {
                    case CallExpr::Callee::Helper:
                        switch (node.helper) {
                            case HelperId::MemRd32:
                                callee = "age::engine::mem::rd32";
                                break;
                            case HelperId::MemRd8:
                                callee = "age::engine::mem::rd8";
                                break;
                            case HelperId::MemWr32:
                                return fail(
                                    error,
                                    WriteErrorKind::UnsupportedHelper,
                                    "mem write helper is not an expression");
                            default:
                                return fail(
                                    error,
                                    WriteErrorKind::UnsupportedHelper,
                                    "unsupported helper id");
                        }
                        break;
                    case CallExpr::Callee::DirectSymbol:
                        if (node.symbol.empty()) {
                            return fail(error,
                                        WriteErrorKind::UnsupportedCallee,
                                        "empty direct callee symbol");
                        }
                        callee = node.symbol;
                        break;
                    case CallExpr::Callee::HostSymbol:
                        return fail(error, WriteErrorKind::UnsupportedCallee,
                                    "host callee symbol is reserved");
                    default:
                        return fail(error, WriteErrorKind::UnsupportedCallee,
                                    "unknown callee kind");
                }
                *out += callee;
                *out += "(";
                for (std::size_t i = 0; i < node.args.size(); ++i) {
                    if (!node.args[i]) {
                        return fail(error, WriteErrorKind::InvalidFunction,
                                    "null call argument");
                    }
                    if (i != 0) {
                        *out += ", ";
                    }
                    if (!render_expr(*node.args[i], signature, out, error)) {
                        return false;
                    }
                }
                *out += ")";
                return true;
            } else {
                return fail(error, WriteErrorKind::UnsupportedNode,
                            "unsupported expression node");
            }
        },
        expr.node);
    return ok;
}

bool render_signature(const FunctionSignature& signature, std::string* out,
                      WriterError* error) {
    const char* ret_text = nullptr;
    if (!ty_text(signature.ret.ty, &ret_text)) {
        return fail(error, WriteErrorKind::UnsupportedType,
                    "unsupported return type");
    }
    if (signature.name.empty()) {
        return fail(error, WriteErrorKind::InvalidFunction,
                    "empty function name");
    }
    std::string text;
    text += ret_text;
    text += " ";
    text += signature.name;
    text += "(";
    for (std::size_t i = 0; i < signature.params.size(); ++i) {
        const ParamDecl& param = signature.params[i];
        const char* param_text = nullptr;
        if (!ty_text(param.type.ty, &param_text)) {
            return fail(error, WriteErrorKind::UnsupportedType,
                        "unsupported parameter type");
        }
        if (param.name.empty()) {
            return fail(error, WriteErrorKind::InvalidFunction,
                        "empty parameter name");
        }
        if (i != 0) {
            text += ", ";
        }
        text += param_text;
        text += " ";
        text += param.name;
    }
    text += ")";
    *out = std::move(text);
    return true;
}

bool render_stmt_text(const Stmt& stmt, const FunctionSignature& signature,
                      std::string* out, WriterError* error);

bool render_stmt_list(const std::vector<StmtPtr>& body, int indent,
                      const FunctionSignature& signature, std::string* out,
                      WriterError* error, bool top_level);

bool render_block(const BlockStmt& block, int base_indent,
                  const FunctionSignature& signature, std::string* out,
                  WriterError* error) {
    if (block.emit_label) {
        if (!block.label_ea.has_value()) {
            return fail(error, WriteErrorKind::InvalidLabel,
                        "block has emit_label but no label EA");
        }
        append_indent(out, base_indent);
        *out += label_name(*block.label_ea);
        *out += ":\n";
    }
    if (block.emit_braces) {
        append_indent(out, base_indent);
        *out += "{\n";
    }
    const int body_indent = base_indent + (block.emit_braces ? 2 : 1);
    if (!render_stmt_list(block.body, body_indent, signature, out, error,
                          false)) {
        return false;
    }
    if (block.emit_braces) {
        append_indent(out, base_indent);
        *out += "}\n";
    }
    return true;
}

bool render_stmt_list(const std::vector<StmtPtr>& body, int indent,
                      const FunctionSignature& signature, std::string* out,
                      WriterError* error, bool top_level) {
    for (std::size_t index = 0; index < body.size(); ++index) {
        const StmtPtr& stmt = body[index];
        if (!stmt) {
            return fail(error, WriteErrorKind::InvalidFunction,
                        "null statement");
        }
        if (stmt->node.valueless_by_exception()) {
            return fail(error, WriteErrorKind::InvalidFunction,
                        "empty statement node");
        }
        if (const auto* block = std::get_if<BlockStmt>(&stmt->node)) {
            const int base_indent = top_level ? 0 : indent;
            if (!render_block(*block, base_indent, signature, out, error)) {
                return false;
            }
            continue;
        }
        append_indent(out, indent);
        if (!render_stmt_text(*stmt, signature, out, error)) {
            return false;
        }
        *out += "\n";
    }
    return true;
}

bool render_stmt_text(const Stmt& stmt, const FunctionSignature& signature,
                      std::string* out, WriterError* error) {
    const bool ok = std::visit(
        [&](const auto& node) -> bool {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, VarDeclStmt>) {
                const char* type_text = nullptr;
                if (!ty_text(node.type.ty, &type_text)) {
                    return fail(error, WriteErrorKind::UnsupportedType,
                                "unsupported declaration type");
                }
                std::string name;
                if (!var_name(node.var, signature, &name, error)) {
                    return false;
                }
                if (node.is_const) {
                    *out += "const ";
                }
                *out += type_text;
                *out += " ";
                *out += name;
                if (node.init.has_value()) {
                    if (!node.init.value()) {
                        return fail(error, WriteErrorKind::InvalidFunction,
                                    "null declaration initializer");
                    }
                    *out += " = ";
                    if (!render_expr(*node.init.value(), signature, out, error)) {
                        return false;
                    }
                }
                *out += ";";
                return true;
            } else if constexpr (std::is_same_v<T, AssignStmt>) {
                std::string name;
                if (!var_name(node.lhs, signature, &name, error)) {
                    return false;
                }
                if (!node.rhs) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null assignment value");
                }
                *out += name;
                *out += " = ";
                if (!render_expr(*node.rhs, signature, out, error)) {
                    return false;
                }
                *out += ";";
                return true;
            } else if constexpr (std::is_same_v<T, ReturnStmt>) {
                *out += "return";
                if (node.value.has_value()) {
                    if (!node.value.value()) {
                        return fail(error, WriteErrorKind::InvalidFunction,
                                    "null return value");
                    }
                    *out += " ";
                    if (!render_expr(*node.value.value(), signature, out, error)) {
                        return false;
                    }
                }
                *out += ";";
                return true;
            } else if constexpr (std::is_same_v<T, GotoStmt>) {
                *out += "goto ";
                *out += label_name(node.target_ea);
                *out += ";";
                return true;
            } else if constexpr (std::is_same_v<T, IfGotoStmt>) {
                if (!node.cond) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null if-goto condition");
                }
                *out += "if (";
                if (!render_expr(*node.cond, signature, out, error)) {
                    return false;
                }
                *out += ") goto ";
                *out += label_name(node.target_ea);
                *out += ";";
                return true;
            } else if constexpr (std::is_same_v<T, HelperCallStmt>) {
                if (node.helper != HelperId::MemWr32) {
                    return fail(error, WriteErrorKind::UnsupportedHelper,
                                "unsupported statement helper");
                }
                if (node.args.size() != 3) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "helper statement requires three arguments");
                }
                for (const ExprPtr& arg : node.args) {
                    if (!arg) {
                        return fail(error, WriteErrorKind::InvalidFunction,
                                    "null helper statement argument");
                    }
                }
                *out += "age::engine::mem::wr32(";
                for (std::size_t i = 0; i < node.args.size(); ++i) {
                    if (i != 0) {
                        *out += ", ";
                    }
                    if (!render_expr(*node.args[i], signature, out, error)) {
                        return false;
                    }
                }
                *out += ");";
                return true;
            } else if constexpr (std::is_same_v<T, BlockStmt>) {
                return fail(error, WriteErrorKind::Internal,
                            "nested block reached statement renderer");
            } else {
                return fail(error, WriteErrorKind::UnsupportedNode,
                            "reserved statement node");
            }
        },
        stmt.node);
    return ok;
}

bool render_function(const Function& fn, RenderedFunction* out,
                     WriterError* error) {
    if (fn.symbol.empty()) {
        return fail(error, WriteErrorKind::InvalidFunction,
                    "empty function symbol");
    }
    if (fn.attrs.is_noexcept || fn.attrs.is_noreturn) {
        return fail(error, WriteErrorKind::UnsupportedAttrs,
                    "function attributes are reserved");
    }
    std::string signature;
    if (!render_signature(fn.signature, &signature, error)) {
        return false;
    }

    RenderedFunction result;
    result.symbol = fn.symbol;
    result.declaration = signature + ";";

    std::string definition;
    for (std::size_t i = 0; i < fn.header_comments.size(); ++i) {
        const CommentLine& comment = fn.header_comments[i];
        if (comment.body.find('\n') != std::string::npos ||
            comment.body.find('\r') != std::string::npos) {
            return fail(error, WriteErrorKind::InvalidFunction,
                        "comment body contains a line terminator");
        }
        definition += "// ";
        definition += comment.body;
        definition += "\n";
    }
    definition += signature;
    definition += " {\n";
    if (!render_stmt_list(fn.body, 1, fn.signature, &definition, error, true)) {
        return false;
    }
    definition += "}";
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

}  // namespace

const char* write_error_kind_name(WriteErrorKind kind) {
    switch (kind) {
        case WriteErrorKind::None: return "None";
        case WriteErrorKind::UnsupportedNode: return "UnsupportedNode";
        case WriteErrorKind::UnsupportedType: return "UnsupportedType";
        case WriteErrorKind::UnsupportedHelper: return "UnsupportedHelper";
        case WriteErrorKind::UnsupportedCallee: return "UnsupportedCallee";
        case WriteErrorKind::UnsupportedAttrs: return "UnsupportedAttrs";
        case WriteErrorKind::InvalidVar: return "InvalidVar";
        case WriteErrorKind::InvalidLabel: return "InvalidLabel";
        case WriteErrorKind::InvalidFunction: return "InvalidFunction";
        case WriteErrorKind::Internal: return "Internal";
    }
    return "";
}

bool write_function(const Function& fn, RenderedFunction* out,
                    WriterError* error) {
    RenderedFunction rendered;
    WriterError local_error;
    if (!render_function(fn, &rendered, &local_error)) {
        if (error != nullptr) {
            *error = std::move(local_error);
        }
        return false;
    }
    if (out != nullptr) {
        *out = std::move(rendered);
    }
    return true;
}

}  // namespace age::engine::codegen::out
