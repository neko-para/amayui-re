// Module 03: structured builder for the output-side C++ syntax model.
#include "codegen/out_builder.h"

#include <utility>

namespace age::engine::codegen::out {
namespace {

bool fail(BuilderError* error, BuildErrorKind kind, std::string detail) {
    if (error != nullptr) {
        error->kind = kind;
        error->detail = std::move(detail);
    }
    return false;
}

Ty binary_result_type(BinaryOp op) {
    switch (op) {
        case BinaryOp::Lt:
        case BinaryOp::Eq:
        case BinaryOp::Ne:
        case BinaryOp::LogAnd:
        case BinaryOp::LogOr:
            return Ty::Bool;
        default:
            return Ty::U32;
    }
}

}  // namespace

bool ty_from_host_value_type(abi::HostValueType type, Ty* out) {
    Ty mapped = Ty::Void;
    switch (type) {
        case abi::HostValueType::Void: mapped = Ty::Void; break;
        case abi::HostValueType::U32: mapped = Ty::U32; break;
        case abi::HostValueType::U64: mapped = Ty::U64; break;
        case abi::HostValueType::F32: mapped = Ty::F32; break;
        case abi::HostValueType::F64: mapped = Ty::F64; break;
        case abi::HostValueType::Ptr: mapped = Ty::PtrU8; break;
        default: return false;
    }
    if (out != nullptr) {
        *out = mapped;
    }
    return true;
}

bool function_signature_from_host(const std::string& function_name,
                                  const abi::HostSignature& host,
                                  FunctionSignature* out,
                                  BuilderError* error) {
    if (function_name.empty()) {
        return fail(error, BuildErrorKind::InvalidSignature,
                    "empty function name");
    }
    FunctionSignature signature;
    signature.name = function_name;
    if (!ty_from_host_value_type(host.ret, &signature.ret.ty)) {
        return fail(error, BuildErrorKind::UnsupportedType,
                    "unsupported host return type");
    }
    std::size_t base_count = 0;
    for (const abi::HostParam& param : host.params) {
        switch (param.origin) {
            case abi::HostParam::Origin::Base:
                ++base_count;
                break;
            case abi::HostParam::Origin::Param:
            case abi::HostParam::Origin::This:
                break;
            default:
                return fail(error, BuildErrorKind::InvalidSignature,
                            "unknown host parameter origin");
        }
        if (param.name.empty()) {
            return fail(error, BuildErrorKind::InvalidSignature,
                        "empty host parameter name");
        }
        ParamDecl decl;
        if (!ty_from_host_value_type(param.type, &decl.type.ty)) {
            return fail(error, BuildErrorKind::UnsupportedType,
                        "unsupported host parameter type");
        }
        decl.name = param.name;
        signature.params.push_back(std::move(decl));
    }
    if (base_count == 0) {
        return fail(error, BuildErrorKind::MissingBase,
                    "host signature has no Base parameter");
    }
    if (base_count != 1) {
        return fail(error, BuildErrorKind::InvalidSignature,
                    "host signature has more than one Base parameter");
    }
    if (out != nullptr) {
        *out = std::move(signature);
    }
    return true;
}

bool resolve_guest_param_index(const abi::HostSignature& host,
                               std::size_t guest_index, u32* out) {
    for (std::size_t i = 0; i < host.params.size(); ++i) {
        const abi::HostParam& param = host.params[i];
        if (param.origin != abi::HostParam::Origin::Base &&
            static_cast<std::size_t>(param.guest_param_index) == guest_index) {
            if (out != nullptr) {
                *out = static_cast<u32>(i);
            }
            return true;
        }
    }
    if (host.params.size() >= 2 &&
        guest_index < host.params.size() - 1) {
        if (out != nullptr) {
            *out = static_cast<u32>(guest_index + 1);
        }
        return true;
    }
    return false;
}

bool resolve_base_param_index(const abi::HostSignature& host, u32* out) {
    for (std::size_t i = 0; i < host.params.size(); ++i) {
        if (host.params[i].origin == abi::HostParam::Origin::Base) {
            if (out != nullptr) {
                *out = static_cast<u32>(i);
            }
            return true;
        }
    }
    return false;
}

bool param_var_for_guest(const abi::HostSignature& host,
                         std::size_t guest_index, VarId* out,
                         BuilderError* error) {
    u32 index = 0;
    if (!resolve_guest_param_index(host, guest_index, &index)) {
        return fail(error, BuildErrorKind::UnmappedParam,
                    "guest parameter has no signature position");
    }
    VarId var;
    var.kind = VarKind::Param;
    var.index = index;
    if (out != nullptr) {
        *out = var;
    }
    return true;
}

bool base_var_for_host(const abi::HostSignature& host, VarId* out,
                       BuilderError* error) {
    u32 index = 0;
    if (!resolve_base_param_index(host, &index)) {
        return fail(error, BuildErrorKind::MissingBase,
                    "host signature has no Base parameter");
    }
    VarId var;
    var.kind = VarKind::Base;
    var.index = index;
    if (out != nullptr) {
        *out = var;
    }
    return true;
}

bool comment_from_header_line(const std::string& line, CommentLine* out) {
    if (line.size() < 3 || line.compare(0, 3, "// ") != 0) {
        return false;
    }
    const std::string body = line.substr(3);
    if (body.find('\n') != std::string::npos ||
        body.find('\r') != std::string::npos) {
        return false;
    }
    if (out != nullptr) {
        out->body = body;
    }
    return true;
}

VarId guest_reg_var(u8 gpr) {
    VarId var;
    var.kind = VarKind::GuestReg;
    var.gpr = gpr;
    return var;
}

VarId saved_slot_var(u8 gpr) {
    VarId var;
    var.kind = VarKind::SavedSlot;
    var.gpr = gpr;
    return var;
}

VarId local_slot_var(std::int32_t ebp_disp) {
    VarId var;
    var.kind = VarKind::LocalSlot;
    var.ebp_disp = ebp_disp;
    return var;
}

VarId flag_var(FlagSlot flag) {
    VarId var;
    var.kind = VarKind::Flag;
    var.flag = flag;
    return var;
}

VarId temp_var(u32 index) {
    VarId var;
    var.kind = VarKind::Temp;
    var.index = index;
    return var;
}

ExprPtr int_lit(IntFormat format, u32 value) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = Ty::U32;
    expr->node = IntLit{value, format};
    return expr;
}

ExprPtr bool_lit(bool value) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = Ty::Bool;
    expr->node = BoolLit{value};
    return expr;
}

ExprPtr var_expr(VarId var, Ty type) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = type;
    expr->node = VarExpr{var};
    return expr;
}

ExprPtr group(ExprPtr inner) {
    const Ty type = inner ? inner->type : Ty::Void;
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = type;
    expr->node = GroupExpr{std::move(inner)};
    return expr;
}

ExprPtr unary(UnaryOp op, ExprPtr value) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = Ty::Bool;
    expr->node = UnaryExpr{op, std::move(value)};
    return expr;
}

ExprPtr binary(BinaryOp op, ExprPtr lhs, ExprPtr rhs) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = binary_result_type(op);
    expr->node = BinaryExpr{op, std::move(lhs), std::move(rhs)};
    return expr;
}

ExprPtr conditional(ExprPtr cond, ExprPtr then_value, ExprPtr else_value) {
    Ty type = Ty::Void;
    if (then_value) {
        type = then_value->type;
    } else if (else_value) {
        type = else_value->type;
    }
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = type;
    expr->node = ConditionalExpr{std::move(cond), std::move(then_value),
                                 std::move(else_value)};
    return expr;
}

ExprPtr cast(Ty type, ExprPtr value) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = type;
    expr->node = CastExpr{type, std::move(value)};
    return expr;
}

ExprPtr helper_call(HelperId helper, std::vector<ExprPtr> args) {
    // Only the value helpers are expression helpers. MemWr32 (void) and any
    // unknown helper fail closed without constructing an expression.
    switch (helper) {
        case HelperId::MemRd32:
        case HelperId::MemRd8:
            break;
        default:
            return nullptr;
    }
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = Ty::U32;
    CallExpr call;
    call.callee = CallExpr::Callee::Helper;
    call.helper = helper;
    call.args = std::move(args);
    expr->node = std::move(call);
    return expr;
}

ExprPtr direct_call(std::string symbol, std::vector<ExprPtr> args) {
    ExprPtr expr = std::make_unique<Expr>();
    expr->type = Ty::U32;
    CallExpr call;
    call.callee = CallExpr::Callee::DirectSymbol;
    call.symbol = std::move(symbol);
    call.args = std::move(args);
    expr->node = std::move(call);
    return expr;
}

StmtPtr var_decl(VarId var, Ty type, bool is_const, ExprPtr init) {
    StmtPtr stmt = std::make_unique<Stmt>();
    VarDeclStmt decl;
    decl.var = var;
    decl.type.ty = type;
    decl.is_const = is_const;
    if (init) {
        decl.init = std::move(init);
    }
    stmt->node = std::move(decl);
    return stmt;
}

StmtPtr helper_call_stmt(HelperId helper, std::vector<ExprPtr> args) {
    // Statement context is exactly void MemWr32 with {base, ea, value}.
    if (helper != HelperId::MemWr32 || args.size() != 3) {
        return nullptr;
    }
    for (const ExprPtr& arg : args) {
        if (!arg) {
            return nullptr;
        }
    }
    StmtPtr stmt = std::make_unique<Stmt>();
    HelperCallStmt call;
    call.helper = helper;
    call.args = std::move(args);
    stmt->node = std::move(call);
    return stmt;
}

StmtPtr assign(VarId lhs, ExprPtr rhs) {
    StmtPtr stmt = std::make_unique<Stmt>();
    stmt->node = AssignStmt{lhs, std::move(rhs)};
    return stmt;
}

StmtPtr return_stmt(ExprPtr value) {
    StmtPtr stmt = std::make_unique<Stmt>();
    ReturnStmt ret;
    if (value) {
        ret.value = std::move(value);
    }
    stmt->node = std::move(ret);
    return stmt;
}

StmtPtr goto_stmt(guest_ea target_ea) {
    StmtPtr stmt = std::make_unique<Stmt>();
    stmt->node = GotoStmt{target_ea};
    return stmt;
}

StmtPtr if_goto(ExprPtr cond, guest_ea target_ea) {
    StmtPtr stmt = std::make_unique<Stmt>();
    stmt->node = IfGotoStmt{std::move(cond), target_ea};
    return stmt;
}

StmtPtr block(guest_ea label_ea, std::vector<StmtPtr> body, bool emit_label,
              bool emit_braces) {
    StmtPtr stmt = std::make_unique<Stmt>();
    BlockStmt blk;
    blk.label_ea = label_ea;
    blk.body = std::move(body);
    blk.emit_label = emit_label;
    blk.emit_braces = emit_braces;
    stmt->node = std::move(blk);
    return stmt;
}

bool FunctionBuilder::init(const std::string& symbol,
                           const std::string& function_name,
                           const abi::HostSignature& host_signature,
                           BuilderError* error) {
    if (symbol.empty()) {
        return fail(error, BuildErrorKind::InvalidSignature,
                    "empty function symbol");
    }
    FunctionSignature signature;
    if (!function_signature_from_host(function_name, host_signature,
                                      &signature, error)) {
        return false;
    }
    Function function;
    function.symbol = symbol;
    function.signature = std::move(signature);
    function_ = std::move(function);
    host_signature_ = host_signature;
    open_block_ = nullptr;
    blocks_started_ = false;
    next_temp_ = 0;
    initialized_ = true;
    return true;
}

bool FunctionBuilder::add_header_comment(CommentLine comment,
                                         BuilderError* error) {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    if (comment.body.find('\n') != std::string::npos ||
        comment.body.find('\r') != std::string::npos) {
        return fail(error, BuildErrorKind::InvalidComment,
                    "comment body contains a line terminator");
    }
    function_.header_comments.push_back(std::move(comment));
    return true;
}

bool FunctionBuilder::add_top_level_decl(VarId var, Ty type, bool is_const,
                                         ExprPtr init,
                                         BuilderError* error) {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    if (open_block_ != nullptr || blocks_started_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "top-level declarations must precede all blocks");
    }
    function_.body.push_back(var_decl(var, type, is_const, std::move(init)));
    return true;
}

bool FunctionBuilder::add_stmt(StmtPtr stmt, BuilderError* error) {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    if (!stmt) {
        return fail(error, BuildErrorKind::InvalidState, "null statement");
    }
    if (open_block_ != nullptr) {
        auto* blk = std::get_if<BlockStmt>(&open_block_->node);
        if (blk == nullptr) {
            return fail(error, BuildErrorKind::InvalidState,
                        "open block state is corrupt");
        }
        blk->body.push_back(std::move(stmt));
        return true;
    }
    function_.body.push_back(std::move(stmt));
    return true;
}

bool FunctionBuilder::begin_block(guest_ea label_ea, BuilderError* error) {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    if (open_block_ != nullptr) {
        return fail(error, BuildErrorKind::InvalidState,
                    "a block is already open");
    }
    StmtPtr stmt = std::make_unique<Stmt>();
    BlockStmt blk;
    blk.label_ea = label_ea;
    blk.emit_label = true;
    blk.emit_braces = true;
    stmt->node = std::move(blk);
    open_block_ = stmt.get();
    blocks_started_ = true;
    function_.body.push_back(std::move(stmt));
    return true;
}

bool FunctionBuilder::end_block(BuilderError* error) {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    if (open_block_ == nullptr) {
        return fail(error, BuildErrorKind::InvalidState,
                    "no block is open");
    }
    open_block_ = nullptr;
    return true;
}

bool FunctionBuilder::add_const_temp(ExprPtr init, VarId* out,
                                     BuilderError* error) {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    if (!init) {
        return fail(error, BuildErrorKind::InvalidState,
                    "null temp initializer");
    }
    const VarId temp = temp_var(next_temp_);
    if (!add_stmt(var_decl(temp, Ty::U32, true, std::move(init)), error)) {
        return false;
    }
    ++next_temp_;
    if (out != nullptr) {
        *out = temp;
    }
    return true;
}

bool FunctionBuilder::guest_param_var(std::size_t guest_index, VarId* out,
                                      BuilderError* error) const {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    return param_var_for_guest(host_signature_, guest_index, out, error);
}

bool FunctionBuilder::base_var(VarId* out, BuilderError* error) const {
    if (!initialized_) {
        return fail(error, BuildErrorKind::InvalidState,
                    "builder is not initialized");
    }
    return base_var_for_host(host_signature_, out, error);
}

}  // namespace age::engine::codegen::out
