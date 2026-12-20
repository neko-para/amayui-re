// Module 03: single writer for the output-side C++ syntax model.
//
// M3a-1 additive observation (design-03-m3-coverage §4.6): when an optional
// WriterTrace is passed, the same traversal also records the canonical
// structural OutNodePath pre-enumeration and TextRange byte offsets. The
// default path (no trace) emits the exact same bytes and failure semantics.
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

struct LocalRange {
    std::string path;
    u64 begin = 0;
    u64 end = 0;
};

struct TraceState {
    WriterTrace* trace = nullptr;
    std::vector<OutputTextRange> ranges;
    std::string failed_path;

    void add(OutputDocument document, const std::string& path, u64 begin,
             u64 end) {
        if (trace != nullptr) {
            ranges.push_back(OutputTextRange{path, document, begin, end});
        }
    }
    void mark_failed(const std::string& path) {
        if (trace != nullptr && failed_path.empty()) {
            failed_path = path;
        }
    }
};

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

bool render_expr(const Expr& expr, const std::string& path,
                 const FunctionSignature& signature, std::string* out,
                 WriterError* error, TraceState& trace);

bool render_operand(const Expr& child, const std::string& path,
                    int parent_precedence, bool is_right,
                    const FunctionSignature& signature, std::string* out,
                    WriterError* error, TraceState& trace) {
    const int child_precedence = expr_precedence(child);
    if (child_precedence < 0) {
        trace.mark_failed(path);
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
    if (!render_expr(child, path, signature, out, error, trace)) {
        return false;
    }
    if (needs_parens) {
        *out += ")";
    }
    return true;
}

bool render_expr(const Expr& expr, const std::string& path,
                 const FunctionSignature& signature, std::string* out,
                 WriterError* error, TraceState& trace) {
    if (expr.node.valueless_by_exception()) {
        trace.mark_failed(path);
        return fail(error, WriteErrorKind::UnsupportedNode,
                    "empty expression node");
    }
    const u64 begin = static_cast<u64>(out->size());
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
                if (!render_expr(*node.inner, path + ".inner", signature, out,
                                 error, trace)) {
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
                return render_operand(*node.value, path + ".value", kPrecUnary,
                                      false, signature, out, error, trace);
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
                if (!render_operand(*node.lhs, path + ".lhs", precedence, false,
                                    signature, out, error, trace)) {
                    return false;
                }
                *out += " ";
                *out += op_text;
                *out += " ";
                return render_operand(*node.rhs, path + ".rhs", precedence, true,
                                      signature, out, error, trace);
            } else if constexpr (std::is_same_v<T, ConditionalExpr>) {
                if (!node.cond || !node.then_value || !node.else_value) {
                    return fail(error, WriteErrorKind::InvalidFunction,
                                "null conditional operand");
                }
                if (!render_operand(*node.cond, path + ".cond",
                                    kPrecConditional + 1, false, signature, out,
                                    error, trace)) {
                    return false;
                }
                *out += " ? ";
                if (!render_operand(*node.then_value, path + ".then_value",
                                    kPrecConditional + 1, false, signature, out,
                                    error, trace)) {
                    return false;
                }
                *out += " : ";
                return render_operand(*node.else_value, path + ".else_value",
                                      kPrecConditional + 1, false, signature,
                                      out, error, trace);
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
                if (!render_expr(*node.value, path + ".value", signature, out,
                                 error, trace)) {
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
                    if (!render_expr(*node.args[i],
                                     path + ".args[" + std::to_string(i) + "]",
                                     signature, out, error, trace)) {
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
    if (!ok) {
        trace.mark_failed(path);
        return false;
    }
    trace.add(kOutputDocumentDefinition, path, begin,
              static_cast<u64>(out->size()));
    return true;
}

bool render_signature(const FunctionSignature& signature,
                      const std::string& path, std::string* out,
                      WriterError* error, TraceState& trace,
                      std::vector<LocalRange>* locals) {
    const char* ret_text = nullptr;
    if (!ty_text(signature.ret.ty, &ret_text)) {
        trace.mark_failed(path);
        return fail(error, WriteErrorKind::UnsupportedType,
                    "unsupported return type");
    }
    if (signature.name.empty()) {
        trace.mark_failed(path);
        return fail(error, WriteErrorKind::InvalidFunction,
                    "empty function name");
    }
    std::string text;
    const u64 ret_begin = 0;
    text += ret_text;
    const u64 ret_end = static_cast<u64>(text.size());
    locals->push_back(LocalRange{path + ".ret", ret_begin, ret_end});
    text += " ";
    const u64 name_begin = static_cast<u64>(text.size());
    text += signature.name;
    const u64 name_end = static_cast<u64>(text.size());
    locals->push_back(LocalRange{path + ".name", name_begin, name_end});
    text += "(";
    for (std::size_t i = 0; i < signature.params.size(); ++i) {
        const ParamDecl& param = signature.params[i];
        const char* param_text = nullptr;
        if (!ty_text(param.type.ty, &param_text)) {
            trace.mark_failed(path);
            return fail(error, WriteErrorKind::UnsupportedType,
                        "unsupported parameter type");
        }
        if (param.name.empty()) {
            trace.mark_failed(path);
            return fail(error, WriteErrorKind::InvalidFunction,
                        "empty parameter name");
        }
        if (i != 0) {
            text += ", ";
        }
        const u64 param_begin = static_cast<u64>(text.size());
        text += param_text;
        text += " ";
        text += param.name;
        const u64 param_end = static_cast<u64>(text.size());
        locals->push_back(LocalRange{
            path + ".params[" + std::to_string(i) + "]", param_begin,
            param_end});
    }
    text += ")";
    *out = std::move(text);
    return true;
}

bool render_stmt_text(const Stmt& stmt, const std::string& path,
                      const FunctionSignature& signature, std::string* out,
                      WriterError* error, TraceState& trace);

bool render_stmt_list(const std::vector<StmtPtr>& body, int indent,
                      const FunctionSignature& signature, std::string* out,
                      WriterError* error, bool top_level,
                      const std::string& list_parent, TraceState& trace);

bool render_block(const BlockStmt& block, int base_indent,
                  const std::string& path, const FunctionSignature& signature,
                  std::string* out, WriterError* error, TraceState& trace) {
    if (block.emit_label) {
        if (!block.label_ea.has_value()) {
            trace.mark_failed(path);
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
                          false, path, trace)) {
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
                      WriterError* error, bool top_level,
                      const std::string& list_parent, TraceState& trace) {
    for (std::size_t index = 0; index < body.size(); ++index) {
        const StmtPtr& stmt = body[index];
        const std::string path =
            list_parent + ".body[" + std::to_string(index) + "]";
        if (!stmt) {
            trace.mark_failed(path);
            return fail(error, WriteErrorKind::InvalidFunction,
                        "null statement");
        }
        if (stmt->node.valueless_by_exception()) {
            trace.mark_failed(path);
            return fail(error, WriteErrorKind::InvalidFunction,
                        "empty statement node");
        }
        if (const auto* block = std::get_if<BlockStmt>(&stmt->node)) {
            const int base_indent = top_level ? 0 : indent;
            const u64 begin = static_cast<u64>(out->size());
            if (!render_block(*block, base_indent, path, signature, out,
                              error, trace)) {
                return false;
            }
            u64 end = static_cast<u64>(out->size());
            if (end > begin && (*out)[static_cast<std::size_t>(end - 1)] == '\n') {
                --end;
            }
            trace.add(kOutputDocumentDefinition, path, begin, end);
            continue;
        }
        append_indent(out, indent);
        const u64 begin = static_cast<u64>(out->size());
        if (!render_stmt_text(*stmt, path, signature, out, error, trace)) {
            return false;
        }
        const u64 end = static_cast<u64>(out->size());
        trace.add(kOutputDocumentDefinition, path, begin, end);
        *out += "\n";
    }
    return true;
}

bool render_stmt_text(const Stmt& stmt, const std::string& path,
                      const FunctionSignature& signature, std::string* out,
                      WriterError* error, TraceState& trace) {
    const u64 begin = static_cast<u64>(out->size());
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
                    if (!render_expr(*node.init.value(), path + ".init",
                                     signature, out, error, trace)) {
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
                if (!render_expr(*node.rhs, path + ".rhs", signature, out,
                                 error, trace)) {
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
                    if (!render_expr(*node.value.value(), path + ".value",
                                     signature, out, error, trace)) {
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
                if (!render_expr(*node.cond, path + ".cond", signature, out,
                                 error, trace)) {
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
                    if (!render_expr(*node.args[i],
                                     path + ".args[" + std::to_string(i) + "]",
                                     signature, out, error, trace)) {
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
    if (!ok) {
        trace.mark_failed(path);
        return false;
    }
    trace.add(kOutputDocumentDefinition, path, begin,
              static_cast<u64>(out->size()));
    return true;
}

void collect_expr_paths(const Expr& expr, const std::string& path,
                        std::vector<std::string>* paths) {
    if (expr.node.valueless_by_exception()) {
        return;
    }
    paths->push_back(path);
    std::visit(
        [&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, GroupExpr>) {
                if (node.inner) {
                    collect_expr_paths(*node.inner, path + ".inner", paths);
                }
            } else if constexpr (std::is_same_v<T, UnaryExpr>) {
                if (node.value) {
                    collect_expr_paths(*node.value, path + ".value", paths);
                }
            } else if constexpr (std::is_same_v<T, BinaryExpr>) {
                if (node.lhs) {
                    collect_expr_paths(*node.lhs, path + ".lhs", paths);
                }
                if (node.rhs) {
                    collect_expr_paths(*node.rhs, path + ".rhs", paths);
                }
            } else if constexpr (std::is_same_v<T, ConditionalExpr>) {
                if (node.cond) {
                    collect_expr_paths(*node.cond, path + ".cond", paths);
                }
                if (node.then_value) {
                    collect_expr_paths(*node.then_value, path + ".then_value",
                                       paths);
                }
                if (node.else_value) {
                    collect_expr_paths(*node.else_value, path + ".else_value",
                                       paths);
                }
            } else if constexpr (std::is_same_v<T, CastExpr>) {
                if (node.value) {
                    collect_expr_paths(*node.value, path + ".value", paths);
                }
            } else if constexpr (std::is_same_v<T, CallExpr>) {
                for (std::size_t i = 0; i < node.args.size(); ++i) {
                    if (node.args[i]) {
                        collect_expr_paths(
                            *node.args[i],
                            path + ".args[" + std::to_string(i) + "]", paths);
                    }
                }
            }
        },
        expr.node);
}

void collect_stmt_list_paths(const std::vector<StmtPtr>& body,
                             const std::string& list_parent,
                             std::vector<std::string>* paths) {
    for (std::size_t index = 0; index < body.size(); ++index) {
        if (!body[index] || body[index]->node.valueless_by_exception()) {
            continue;
        }
        const std::string path =
            list_parent + ".body[" + std::to_string(index) + "]";
        const Stmt& stmt = *body[index];
        if (const auto* block = std::get_if<BlockStmt>(&stmt.node)) {
            paths->push_back(path);
            collect_stmt_list_paths(block->body, path, paths);
            continue;
        }
        if (std::holds_alternative<HostCallStmt>(stmt.node) ||
            std::holds_alternative<SwitchStmt>(stmt.node) ||
            std::holds_alternative<TryCatchStmt>(stmt.node) ||
            std::holds_alternative<GuardStmt>(stmt.node) ||
            std::holds_alternative<ThrowStmt>(stmt.node)) {
            continue;  // reserved nodes are not B6 nodes; writer fails closed
        }
        paths->push_back(path);
        std::visit(
            [&](const auto& node) {
                using T = std::decay_t<decltype(node)>;
                if constexpr (std::is_same_v<T, VarDeclStmt>) {
                    if (node.init.has_value() && node.init.value()) {
                        collect_expr_paths(*node.init.value(), path + ".init",
                                           paths);
                    }
                } else if constexpr (std::is_same_v<T, AssignStmt>) {
                    if (node.rhs) {
                        collect_expr_paths(*node.rhs, path + ".rhs", paths);
                    }
                } else if constexpr (std::is_same_v<T, ReturnStmt>) {
                    if (node.value.has_value() && node.value.value()) {
                        collect_expr_paths(*node.value.value(), path + ".value",
                                           paths);
                    }
                } else if constexpr (std::is_same_v<T, IfGotoStmt>) {
                    if (node.cond) {
                        collect_expr_paths(*node.cond, path + ".cond", paths);
                    }
                } else if constexpr (std::is_same_v<T, HelperCallStmt>) {
                    for (std::size_t i = 0; i < node.args.size(); ++i) {
                        if (node.args[i]) {
                            collect_expr_paths(
                                *node.args[i],
                                path + ".args[" + std::to_string(i) + "]",
                                paths);
                        }
                    }
                }
            },
            stmt.node);
    }
}

void collect_out_paths(const Function& fn, std::vector<std::string>* paths) {
    paths->push_back("fn");
    paths->push_back("fn.signature");
    paths->push_back("fn.signature.ret");
    paths->push_back("fn.signature.name");
    for (std::size_t i = 0; i < fn.signature.params.size(); ++i) {
        paths->push_back("fn.signature.params[" + std::to_string(i) + "]");
    }
    for (std::size_t i = 0; i < fn.header_comments.size(); ++i) {
        paths->push_back("fn.header_comment[" + std::to_string(i) + "]");
    }
    collect_stmt_list_paths(fn.body, "fn", paths);
}

bool render_function(const Function& fn, RenderedFunction* out,
                     WriterError* error, TraceState& trace) {
    if (fn.symbol.empty()) {
        trace.mark_failed("fn");
        return fail(error, WriteErrorKind::InvalidFunction,
                    "empty function symbol");
    }
    if (fn.attrs.is_noexcept || fn.attrs.is_noreturn) {
        trace.mark_failed("fn");
        return fail(error, WriteErrorKind::UnsupportedAttrs,
                    "function attributes are reserved");
    }
    std::string signature;
    std::vector<LocalRange> locals;
    if (!render_signature(fn.signature, "fn.signature", &signature, error,
                          trace, &locals)) {
        return false;
    }

    RenderedFunction result;
    result.symbol = fn.symbol;
    result.declaration = signature + ";";
    trace.add(kOutputDocumentDeclaration, "fn", 0,
              static_cast<u64>(result.declaration.size()));
    trace.add(kOutputDocumentDeclaration, "fn.signature", 0,
              static_cast<u64>(signature.size()));
    for (const LocalRange& range : locals) {
        trace.add(kOutputDocumentDeclaration, range.path, range.begin,
                  range.end);
    }

    std::string definition;
    for (std::size_t i = 0; i < fn.header_comments.size(); ++i) {
        const CommentLine& comment = fn.header_comments[i];
        if (comment.body.find('\n') != std::string::npos ||
            comment.body.find('\r') != std::string::npos) {
            trace.mark_failed("fn.header_comment[" + std::to_string(i) + "]");
            return fail(error, WriteErrorKind::InvalidFunction,
                        "comment body contains a line terminator");
        }
        const u64 begin = static_cast<u64>(definition.size());
        definition += "// ";
        definition += comment.body;
        definition += "\n";
        trace.add(kOutputDocumentDefinition,
                  "fn.header_comment[" + std::to_string(i) + "]", begin,
                  static_cast<u64>(definition.size()));
    }
    const u64 signature_begin = static_cast<u64>(definition.size());
    definition += signature;
    trace.add(kOutputDocumentDefinition, "fn.signature", signature_begin,
              signature_begin + static_cast<u64>(signature.size()));
    for (const LocalRange& range : locals) {
        trace.add(kOutputDocumentDefinition, range.path,
                  signature_begin + range.begin, signature_begin + range.end);
    }
    definition += " {\n";
    if (!render_stmt_list(fn.body, 1, fn.signature, &definition, error, true,
                          "fn", trace)) {
        return false;
    }
    definition += "}";
    trace.add(kOutputDocumentDefinition, "fn", 0,
              static_cast<u64>(definition.size()));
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
                    WriterError* error, WriterTrace* trace) {
    if (trace != nullptr) {
        *trace = WriterTrace{};
        trace->declared_paths.clear();
        collect_out_paths(fn, &trace->declared_paths);
    }
    TraceState state;
    state.trace = trace;
    RenderedFunction rendered;
    WriterError local_error;
    if (!render_function(fn, &rendered, &local_error, state)) {
        if (error != nullptr) {
            *error = std::move(local_error);
        }
        if (trace != nullptr) {
            trace->success = false;
            trace->ranges.clear();
            trace->failed_node_path.reset();
            if (!state.failed_path.empty()) {
                trace->failed_node_path = state.failed_path;
            }
        }
        return false;
    }
    if (out != nullptr) {
        *out = std::move(rendered);
    }
    if (trace != nullptr) {
        trace->success = true;
        trace->ranges = std::move(state.ranges);
        canonicalize_output_text_ranges(&trace->ranges);
        trace->failed_node_path.reset();
    }
    return true;
}

}  // namespace age::engine::codegen::out
