// Module 03 R1.1 output-model probe.
//
// Pure unit test for the output-side C++ syntax model, the single writer and
// the builder foundation. It does not read AGE assets, .lst files, saves or
// game installs, and it does not touch CfgEmitter / its callers / the R0
// characterization baseline.
//
// Coverage:
//   - the single HostValueType -> out::Ty mapping and function signature /
//     declaration rendering, including exact equivalence with
//     abi::host_signature_text for representative ABI shapes;
//   - VarId::Base / VarId::Param resolution from HostSignature (basic,
//     thiscall, fastcall, base-not-first, legacy fallback, fail-closed);
//   - every R1 node/type/literal format (incl. the mask literals used by
//     CfgEmitter: 0xffu/0x80u/0x80000000u/0xffffffffu/0xffffff00u/0xffff00ffu);
//   - GroupExpr preservation, precedence/associativity, unary/binary/
//     conditional/cast/call expressions, labels/goto/if-goto (all 14 condition
//     shapes), block layout/indentation/blank lines/no trailing newline,
//     CommentLine prefix handling and declaration/definition rendering;
//   - reserved nodes/types/callees/helpers/attributes fail closed;
//   - helper context whitelist: HelperCallStmt only accepts void MemWr32 with
//     three non-null args; CallExpr helpers only accept MemRd32/MemRd8;
//   - writer failure atomicity (*out untouched on failure).
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "age/contracts/types.h"
#include "codegen/out_builder.h"
#include "codegen/out_model.h"
#include "codegen/out_writer.h"

namespace {

using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::HostParam;
using age::engine::abi::HostSignature;
using age::engine::abi::HostValueType;
using namespace age::engine::codegen::out;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

void expect_eq(const std::string& actual, const std::string& expected,
               const char* label, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL line %d: %s differs\n--- expected ---\n%s\n"
                     "--- actual ---\n%s\n",
                     line, label, expected.c_str(), actual.c_str());
    }
}

#define EXPECT_EQ(actual, expected) \
    expect_eq((actual), (expected), #actual, __LINE__)

RenderedFunction sentinel_rendered() {
    RenderedFunction result;
    result.symbol = "SENTINEL_SYMBOL";
    result.declaration = "SENTINEL_DECLARATION";
    result.definition = "SENTINEL_DEFINITION";
    result.line_map.push_back(LineMapEntry{7u, 0xDEADBEEFu});
    return result;
}

bool same_rendered(const RenderedFunction& a, const RenderedFunction& b) {
    if (a.symbol != b.symbol || a.declaration != b.declaration ||
        a.definition != b.definition ||
        a.line_map.size() != b.line_map.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.line_map.size(); ++i) {
        if (a.line_map[i].line != b.line_map[i].line ||
            a.line_map[i].ea != b.line_map[i].ea) {
            return false;
        }
    }
    return true;
}

void expect_write_ok(const Function& fn, RenderedFunction* out,
                     const char* label, int line) {
    *out = sentinel_rendered();
    WriterError error;
    error.kind = WriteErrorKind::Internal;
    error.detail = "sentinel";
    ++g_checks;
    if (!write_function(fn, out, &error)) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL line %d: %s write_function failed (kind=%d "
                     "detail=%s)\n",
                     line, label, static_cast<int>(error.kind),
                     error.detail.c_str());
        return;
    }
    if (error.kind != WriteErrorKind::Internal ||
        error.detail != "sentinel") {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL line %d: %s writer success changed *error\n", line,
                     label);
    }
}

void expect_write_fail(const Function& fn, WriteErrorKind expected_kind,
                       const char* label, int line) {
    RenderedFunction out = sentinel_rendered();
    WriterError error;
    error.kind = WriteErrorKind::None;
    error.detail = "SENTINEL_ERROR";
    ++g_checks;
    if (write_function(fn, &out, &error)) {
        ++g_failures;
        std::fprintf(stderr, "FAIL line %d: %s expected write failure\n",
                     line, label);
        return;
    }
    if (error.kind != expected_kind) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL line %d: %s error kind %d != %d (detail=%s)\n",
                     line, label, static_cast<int>(error.kind),
                     static_cast<int>(expected_kind), error.detail.c_str());
    }
    if (error.detail == "SENTINEL_ERROR") {
        ++g_failures;
        std::fprintf(stderr, "FAIL line %d: %s *error not filled\n", line,
                     label);
    }
    if (!same_rendered(out, sentinel_rendered())) {
        ++g_failures;
        std::fprintf(stderr, "FAIL line %d: %s *out modified on failure\n",
                     line, label);
    }
}

#define EXPECT_WRITE_OK(fn, out, label) \
    expect_write_ok((fn), (out), (label), __LINE__)
#define EXPECT_WRITE_FAIL(fn, kind, label) \
    expect_write_fail((fn), (kind), (label), __LINE__)

HostParam hp(HostValueType type, const std::string& name,
             HostParam::Origin origin, u16 guest_index = 0) {
    HostParam param;
    param.type = type;
    param.name = name;
    param.origin = origin;
    param.guest_param_index = guest_index;
    return param;
}

Function make_base_function(const std::string& name = "lift_fn_1_70001000") {
    Function fn;
    fn.symbol = "age::engine::generated::" + name;
    fn.signature.name = name;
    fn.signature.ret.ty = Ty::U32;
    fn.signature.params.push_back(ParamDecl{TypeRef{Ty::PtrU8}, "base"});
    fn.signature.params.push_back(ParamDecl{TypeRef{Ty::U32}, "a0"});
    return fn;
}

VarId base_at(u32 index) {
    VarId var;
    var.kind = VarKind::Base;
    var.index = index;
    return var;
}

VarId param_at(u32 index) {
    VarId var;
    var.kind = VarKind::Param;
    var.index = index;
    return var;
}

// ---------------------------------------------------------------------------
// Types and signature/declaration rendering.
// ---------------------------------------------------------------------------
void test_types_and_signatures() {
    {
        Function fn;
        fn.symbol = "sym_void";
        fn.signature.name = "fn_void";
        fn.signature.ret.ty = Ty::Void;
        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "void_fn");
        EXPECT_EQ(out.symbol, std::string("sym_void"));
        EXPECT_EQ(out.declaration, std::string("void fn_void();"));
        EXPECT_EQ(out.definition, std::string("void fn_void() {\n}"));
    }
    {
        Function fn;
        fn.symbol = "sym_all";
        fn.signature.name = "fn_all";
        fn.signature.ret.ty = Ty::U32;
        fn.signature.params = {
            ParamDecl{TypeRef{Ty::PtrU8}, "base"},
            ParamDecl{TypeRef{Ty::U32}, "a0"},
            ParamDecl{TypeRef{Ty::U64}, "a1"},
            ParamDecl{TypeRef{Ty::F32}, "f32"},
            ParamDecl{TypeRef{Ty::F64}, "f64"},
        };
        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "all_types");
        const std::string sig =
            "u32 fn_all(std::uint8_t* base, u32 a0, u64 a1, float f32, "
            "double f64)";
        EXPECT_EQ(out.declaration, sig + ";");
        EXPECT_EQ(out.definition, sig + " {\n}");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(flag_var(FlagSlot::Cf), Ty::Bool, false,
                                   bool_lit(false)));
        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "bool_flag_decl");
        EXPECT_EQ(out.definition,
                  std::string("u32 lift_fn_1_70001000(std::uint8_t* base, "
                              "u32 a0) {\n"
                              "    bool f_cf = false;\n"
                              "}"));
    }
    {
        Function fn = make_base_function();
        fn.signature.params.push_back(
            ParamDecl{TypeRef{Ty::Reserved}, "reserved"});
        RenderedFunction out;
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedType,
                          "reserved_param_type");
    }
    {
        Function fn = make_base_function();
        fn.signature.ret.ty = Ty::Reserved;
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedType,
                          "reserved_return_type");
    }
    {
        Function fn = make_base_function();
        fn.signature.params.push_back(
            ParamDecl{TypeRef{static_cast<Ty>(0x7f)}, "unknown"});
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedType,
                          "unknown_param_type");
    }
}

// ---------------------------------------------------------------------------
// Literal formats.
// ---------------------------------------------------------------------------
void test_int_literals() {
    Function fn = make_base_function();
    fn.body.push_back(var_decl(guest_reg_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0)));
    std::vector<StmtPtr> body;
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexFixed8U32, 0u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexFixed8U32, 8u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexFixed8U32, 0xfffffff0u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexFixed8U32, 0x00000007u)));
    body.push_back(assign(guest_reg_var(0), int_lit(IntFormat::HexU32, 0u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexU32, 0xffu)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexU32, 0x80u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexU32, 0x80000000u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexU32, 0xffffffffu)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexU32, 0xffffff00u)));
    body.push_back(assign(guest_reg_var(0),
                          int_lit(IntFormat::HexU32, 0xffff00ffu)));
    body.push_back(assign(guest_reg_var(0), int_lit(IntFormat::Dec, 31u)));
    body.push_back(assign(guest_reg_var(0), int_lit(IntFormat::Dec, 32u)));
    body.push_back(assign(guest_reg_var(0), int_lit(IntFormat::DecU32, 0u)));
    body.push_back(assign(guest_reg_var(0), int_lit(IntFormat::DecU32, 1u)));
    fn.body.push_back(block(0x70001000u, std::move(body)));
    RenderedFunction out;
    EXPECT_WRITE_OK(fn, &out, "int_literals");
    EXPECT_EQ(out.definition,
              std::string(
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                  "    u32 r_eax = 0u;\n"
                  "L_70001000:\n"
                  "{\n"
                  "        r_eax = 0x00000000u;\n"
                  "        r_eax = 0x00000008u;\n"
                  "        r_eax = 0xfffffff0u;\n"
                  "        r_eax = 0x00000007u;\n"
                  "        r_eax = 0x0u;\n"
                  "        r_eax = 0xffu;\n"
                  "        r_eax = 0x80u;\n"
                  "        r_eax = 0x80000000u;\n"
                  "        r_eax = 0xffffffffu;\n"
                  "        r_eax = 0xffffff00u;\n"
                  "        r_eax = 0xffff00ffu;\n"
                  "        r_eax = 31;\n"
                  "        r_eax = 32;\n"
                  "        r_eax = 0u;\n"
                  "        r_eax = 1u;\n"
                  "}\n"
                  "}"));
}

// ---------------------------------------------------------------------------
// Variables (all VarKind/name forms).
// ---------------------------------------------------------------------------
void test_variables() {
    Function fn = make_base_function();
    fn.body.push_back(var_decl(guest_reg_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(guest_reg_var(1), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(saved_slot_var(6), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(local_slot_var(-8), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(local_slot_var(4), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(local_slot_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Cf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Zf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Sf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Of), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(temp_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    std::vector<StmtPtr> body;
    body.push_back(assign(guest_reg_var(0), var_expr(base_at(0))));
    body.push_back(assign(guest_reg_var(0), var_expr(param_at(1))));
    body.push_back(assign(guest_reg_var(0), var_expr(guest_reg_var(1))));
    body.push_back(assign(guest_reg_var(0), var_expr(saved_slot_var(6))));
    body.push_back(assign(guest_reg_var(0), var_expr(local_slot_var(-8))));
    body.push_back(assign(guest_reg_var(0), var_expr(local_slot_var(4))));
    body.push_back(assign(guest_reg_var(0), var_expr(temp_var(0))));
    body.push_back(assign(flag_var(FlagSlot::Cf), var_expr(flag_var(FlagSlot::Zf), Ty::Bool)));
    body.push_back(assign(flag_var(FlagSlot::Zf), bool_lit(true)));
    body.push_back(assign(flag_var(FlagSlot::Sf), bool_lit(false)));
    fn.body.push_back(block(0x70001000u, std::move(body)));
    RenderedFunction out;
    EXPECT_WRITE_OK(fn, &out, "variables");
    EXPECT_EQ(out.definition,
              std::string(
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                  "    u32 r_eax = 0u;\n"
                  "    u32 r_ecx = 0u;\n"
                  "    u32 saved_esi = 0u;\n"
                  "    u32 local_m8 = 0u;\n"
                  "    u32 local_p4 = 0u;\n"
                  "    u32 local_p0 = 0u;\n"
                  "    bool f_cf = false;\n"
                  "    bool f_zf = false;\n"
                  "    bool f_sf = false;\n"
                  "    bool f_of = false;\n"
                  "    u32 t0 = 0u;\n"
                  "L_70001000:\n"
                  "{\n"
                  "        r_eax = base;\n"
                  "        r_eax = a0;\n"
                  "        r_eax = r_ecx;\n"
                  "        r_eax = saved_esi;\n"
                  "        r_eax = local_m8;\n"
                  "        r_eax = local_p4;\n"
                  "        r_eax = t0;\n"
                  "        f_cf = f_zf;\n"
                  "        f_zf = true;\n"
                  "        f_sf = false;\n"
                  "}\n"
                  "}"));
}

// ---------------------------------------------------------------------------
// Block layout / indentation / no blank lines / no trailing newline.
// ---------------------------------------------------------------------------
void test_blocks_layout() {
    Function fn = make_base_function();
    fn.body.push_back(var_decl(guest_reg_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    {
        std::vector<StmtPtr> first;
        first.push_back(assign(guest_reg_var(0),
                               int_lit(IntFormat::DecU32, 0u)));
        first.push_back(goto_stmt(0x0040100fu));
        fn.body.push_back(block(0x00401000u, std::move(first)));
    }
    {
        std::vector<StmtPtr> second;
        second.push_back(return_stmt(var_expr(guest_reg_var(0))));
        fn.body.push_back(block(0x0040100fu, std::move(second)));
    }
    fn.body.push_back(block(0x00401020u, {}));
    RenderedFunction out;
    EXPECT_WRITE_OK(fn, &out, "blocks_layout");
    const std::string expected =
        "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
        "    u32 r_eax = 0u;\n"
        "L_00401000:\n"
        "{\n"
        "        r_eax = 0u;\n"
        "        goto L_0040100f;\n"
        "}\n"
        "L_0040100f:\n"
        "{\n"
        "        return r_eax;\n"
        "}\n"
        "L_00401020:\n"
        "{\n"
        "}\n"
        "}";
    EXPECT_EQ(out.definition, expected);
    CHECK(out.definition.back() == '}');
    CHECK(out.definition.find("\n\n") == std::string::npos);
    CHECK(out.definition.find('\n') != std::string::npos);

    {
        Function bad = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        BlockStmt blk;
        blk.label_ea = std::nullopt;
        blk.emit_label = true;
        blk.emit_braces = true;
        stmt->node = std::move(blk);
        bad.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(bad, WriteErrorKind::InvalidLabel,
                          "block_missing_label");
    }
}

// ---------------------------------------------------------------------------
// Group / precedence / expression nodes.
// ---------------------------------------------------------------------------
void test_expressions() {
    auto reg_e = [](u8 index) {
        return var_expr(guest_reg_var(index));
    };
    auto flag_e = [](FlagSlot slot) {
        return var_expr(flag_var(slot), Ty::Bool);
    };
    const auto base_e = [&]() { return var_expr(base_at(0)); };

    Function fn = make_base_function();
    fn.body.push_back(var_decl(guest_reg_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(guest_reg_var(1), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(guest_reg_var(2), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Cf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Zf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Of), Ty::Bool, false,
                               bool_lit(false)));

    std::vector<StmtPtr> body;
    body.push_back(assign(guest_reg_var(0),
                          group(int_lit(IntFormat::HexFixed8U32, 8u))));
    body.push_back(assign(
        guest_reg_var(0),
        group(binary(BinaryOp::Add, reg_e(0),
                     int_lit(IntFormat::HexFixed8U32, 8u)))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Add, reg_e(0),
               int_lit(IntFormat::HexFixed8U32, 8u))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Sub, reg_e(0),
               int_lit(IntFormat::HexFixed8U32, 8u))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Mul, reg_e(0), int_lit(IntFormat::DecU32, 4u))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Add, reg_e(0),
               binary(BinaryOp::Mul, reg_e(1), reg_e(2)))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Mul,
               binary(BinaryOp::Add, reg_e(0), reg_e(1)), reg_e(2))));
    body.push_back(assign(guest_reg_var(0),
                          binary(BinaryOp::BitAnd, reg_e(0), reg_e(1))));
    body.push_back(assign(guest_reg_var(0),
                          binary(BinaryOp::BitOr, reg_e(0), reg_e(1))));
    body.push_back(assign(guest_reg_var(0),
                          binary(BinaryOp::BitXor, reg_e(0), reg_e(1))));
    body.push_back(assign(guest_reg_var(0),
                          binary(BinaryOp::Shl, reg_e(0),
                                 int_lit(IntFormat::Dec, 32u))));
    body.push_back(assign(guest_reg_var(0),
                          binary(BinaryOp::Shr, reg_e(0),
                                 int_lit(IntFormat::Dec, 31u))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::BitAnd,
               binary(BinaryOp::BitOr, reg_e(0), reg_e(1)), reg_e(2))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::BitOr, reg_e(0),
               binary(BinaryOp::BitAnd, reg_e(1), reg_e(2)))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Sub, reg_e(0),
               binary(BinaryOp::Sub, reg_e(0), reg_e(1)))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Sub, binary(BinaryOp::Sub, reg_e(0), reg_e(1)),
               reg_e(2))));
    body.push_back(assign(flag_var(FlagSlot::Cf),
                          binary(BinaryOp::Lt, reg_e(0), reg_e(1))));
    body.push_back(assign(flag_var(FlagSlot::Cf),
                          binary(BinaryOp::Eq, reg_e(0), reg_e(1))));
    body.push_back(assign(flag_var(FlagSlot::Cf),
                          binary(BinaryOp::Ne, reg_e(0), reg_e(1))));
    body.push_back(assign(flag_var(FlagSlot::Cf),
                          binary(BinaryOp::LogAnd, flag_e(FlagSlot::Zf),
                                 flag_e(FlagSlot::Of))));
    body.push_back(assign(flag_var(FlagSlot::Cf),
                          binary(BinaryOp::LogOr, flag_e(FlagSlot::Zf),
                                 flag_e(FlagSlot::Of))));
    body.push_back(assign(
        flag_var(FlagSlot::Cf),
        binary(BinaryOp::Lt,
               binary(BinaryOp::Eq, reg_e(0), reg_e(1)), reg_e(2))));
    body.push_back(assign(
        flag_var(FlagSlot::Cf),
        binary(BinaryOp::Eq,
               binary(BinaryOp::Lt, reg_e(0), reg_e(1)), reg_e(2))));
    body.push_back(assign(flag_var(FlagSlot::Cf),
                          unary(UnaryOp::Not, flag_e(FlagSlot::Zf))));
    body.push_back(assign(
        flag_var(FlagSlot::Cf),
        unary(UnaryOp::Not,
              binary(BinaryOp::LogAnd, flag_e(FlagSlot::Zf),
                     flag_e(FlagSlot::Of)))));
    body.push_back(assign(
        flag_var(FlagSlot::Cf),
        binary(BinaryOp::LogAnd,
               unary(UnaryOp::Not, flag_e(FlagSlot::Zf)),
               unary(UnaryOp::Not, flag_e(FlagSlot::Of)))));
    body.push_back(assign(
        guest_reg_var(0),
        conditional(flag_e(FlagSlot::Cf), int_lit(IntFormat::DecU32, 1u),
                    int_lit(IntFormat::DecU32, 0u))));
    body.push_back(assign(
        guest_reg_var(0),
        group(binary(
            BinaryOp::Sub, int_lit(IntFormat::DecU32, 0u),
            group(conditional(flag_e(FlagSlot::Cf),
                              int_lit(IntFormat::DecU32, 1u),
                              int_lit(IntFormat::DecU32, 0u)))))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::Add,
               conditional(flag_e(FlagSlot::Cf),
                           int_lit(IntFormat::DecU32, 1u),
                           int_lit(IntFormat::DecU32, 0u)),
               int_lit(IntFormat::DecU32, 1u))));
    body.push_back(assign(
        guest_reg_var(0),
        conditional(binary(BinaryOp::Lt, reg_e(0), reg_e(1)),
                    int_lit(IntFormat::DecU32, 1u),
                    int_lit(IntFormat::DecU32, 0u))));
    body.push_back(assign(
        guest_reg_var(0),
        conditional(flag_e(FlagSlot::Cf), int_lit(IntFormat::DecU32, 1u),
                    conditional(flag_e(FlagSlot::Zf),
                                int_lit(IntFormat::DecU32, 2u),
                                int_lit(IntFormat::DecU32, 3u)))));
    body.push_back(assign(guest_reg_var(0), cast(Ty::U32, reg_e(0))));
    body.push_back(assign(guest_reg_var(0), cast(Ty::U64, reg_e(0))));
    body.push_back(assign(
        guest_reg_var(0),
        cast(Ty::U32, binary(BinaryOp::Add, reg_e(0),
                             int_lit(IntFormat::DecU32, 1u)))));
    body.push_back(assign(
        guest_reg_var(0),
        helper_call(HelperId::MemRd32,
                    [&]() {
                        std::vector<ExprPtr> args;
                        args.push_back(base_e());
                        args.push_back(group(binary(
                            BinaryOp::Add, reg_e(1),
                            int_lit(IntFormat::HexFixed8U32, 8u))));
                        return args;
                    }())));
    body.push_back(assign(
        guest_reg_var(0),
        cast(Ty::U32,
             helper_call(HelperId::MemRd8,
                         [&]() {
                             std::vector<ExprPtr> args;
                             args.push_back(base_e());
                             args.push_back(group(binary(
                                 BinaryOp::Add, reg_e(1),
                                 int_lit(IntFormat::HexFixed8U32, 8u))));
                             return args;
                         }()))));
    body.push_back(assign(
        guest_reg_var(0),
        helper_call(
            HelperId::MemRd32,
            [&]() {
                std::vector<ExprPtr> args;
                args.push_back(base_e());
                args.push_back(group(binary(
                    BinaryOp::Add, reg_e(1),
                    group(binary(BinaryOp::Mul, reg_e(2),
                                 int_lit(IntFormat::DecU32, 4u))))));
                return args;
            }())));
    body.push_back(assign(
        guest_reg_var(0),
        helper_call(
            HelperId::MemRd32,
            [&]() {
                std::vector<ExprPtr> args;
                args.push_back(base_e());
                args.push_back(group(binary(
                    BinaryOp::Add,
                    binary(BinaryOp::Add, reg_e(1),
                           group(binary(BinaryOp::Mul, reg_e(2),
                                        int_lit(IntFormat::DecU32, 8u)))),
                    int_lit(IntFormat::HexFixed8U32, 8u))));
                return args;
            }())));
    body.push_back(assign(
        guest_reg_var(0),
        direct_call("age::engine::generated::lift_fn_1_70002000",
                    [&]() {
                        std::vector<ExprPtr> args;
                        args.push_back(base_e());
                        args.push_back(reg_e(0));
                        args.push_back(
                            int_lit(IntFormat::HexFixed8U32, 8u));
                        return args;
                    }())));
    body.push_back(assign(
        guest_reg_var(0),
        binary(BinaryOp::BitOr,
               group(binary(BinaryOp::Shl, cast(Ty::U64, reg_e(2)),
                            int_lit(IntFormat::Dec, 32u))),
               cast(Ty::U64, reg_e(0)))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(
            BinaryOp::BitOr,
            group(binary(BinaryOp::BitAnd, reg_e(0),
                         int_lit(IntFormat::HexU32, 0xffffff00u))),
            group(binary(BinaryOp::BitAnd, cast(Ty::U32, reg_e(1)),
                         int_lit(IntFormat::HexU32, 0xffu))))));
    body.push_back(assign(
        guest_reg_var(0),
        binary(
            BinaryOp::BitOr,
            group(binary(BinaryOp::BitAnd, reg_e(0),
                         int_lit(IntFormat::HexU32, 0xffff00ffu))),
            group(binary(
                BinaryOp::Shl,
                group(binary(BinaryOp::BitAnd, cast(Ty::U32, reg_e(1)),
                             int_lit(IntFormat::HexU32, 0xffu))),
                int_lit(IntFormat::Dec, 8u))))));
    body.push_back(assign(
        flag_var(FlagSlot::Cf),
        group(binary(
            BinaryOp::LogOr,
            group(binary(BinaryOp::Lt, reg_e(0), reg_e(1))),
            group(binary(
                BinaryOp::LogAnd, flag_e(FlagSlot::Cf),
                binary(BinaryOp::Eq, reg_e(0), reg_e(1))))))));
    fn.body.push_back(block(0x70001000u, std::move(body)));

    RenderedFunction out;
    EXPECT_WRITE_OK(fn, &out, "expressions");
    EXPECT_EQ(out.definition,
              std::string(
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                  "    u32 r_eax = 0u;\n"
                  "    u32 r_ecx = 0u;\n"
                  "    u32 r_edx = 0u;\n"
                  "    bool f_cf = false;\n"
                  "    bool f_zf = false;\n"
                  "    bool f_of = false;\n"
                  "L_70001000:\n"
                  "{\n"
                  "        r_eax = (0x00000008u);\n"
                  "        r_eax = (r_eax + 0x00000008u);\n"
                  "        r_eax = r_eax + 0x00000008u;\n"
                  "        r_eax = r_eax - 0x00000008u;\n"
                  "        r_eax = r_eax * 4u;\n"
                  "        r_eax = r_eax + r_ecx * r_edx;\n"
                  "        r_eax = (r_eax + r_ecx) * r_edx;\n"
                  "        r_eax = r_eax & r_ecx;\n"
                  "        r_eax = r_eax | r_ecx;\n"
                  "        r_eax = r_eax ^ r_ecx;\n"
                  "        r_eax = r_eax << 32;\n"
                  "        r_eax = r_eax >> 31;\n"
                  "        r_eax = (r_eax | r_ecx) & r_edx;\n"
                  "        r_eax = r_eax | r_ecx & r_edx;\n"
                  "        r_eax = r_eax - (r_eax - r_ecx);\n"
                  "        r_eax = r_eax - r_ecx - r_edx;\n"
                  "        f_cf = r_eax < r_ecx;\n"
                  "        f_cf = r_eax == r_ecx;\n"
                  "        f_cf = r_eax != r_ecx;\n"
                  "        f_cf = f_zf && f_of;\n"
                  "        f_cf = f_zf || f_of;\n"
                  "        f_cf = (r_eax == r_ecx) < r_edx;\n"
                  "        f_cf = r_eax < r_ecx == r_edx;\n"
                  "        f_cf = !f_zf;\n"
                  "        f_cf = !(f_zf && f_of);\n"
                  "        f_cf = !f_zf && !f_of;\n"
                  "        r_eax = f_cf ? 1u : 0u;\n"
                  "        r_eax = (0u - (f_cf ? 1u : 0u));\n"
                  "        r_eax = (f_cf ? 1u : 0u) + 1u;\n"
                  "        r_eax = r_eax < r_ecx ? 1u : 0u;\n"
                  "        r_eax = f_cf ? 1u : (f_zf ? 2u : 3u);\n"
                  "        r_eax = static_cast<u32>(r_eax);\n"
                  "        r_eax = static_cast<u64>(r_eax);\n"
                  "        r_eax = static_cast<u32>(r_eax + 1u);\n"
                  "        r_eax = age::engine::mem::rd32(base, (r_ecx + "
                  "0x00000008u));\n"
                  "        r_eax = static_cast<u32>(age::engine::mem::rd8("
                  "base, (r_ecx + 0x00000008u)));\n"
                  "        r_eax = age::engine::mem::rd32(base, (r_ecx + "
                  "(r_edx * 4u)));\n"
                  "        r_eax = age::engine::mem::rd32(base, (r_ecx + "
                  "(r_edx * 8u) + 0x00000008u));\n"
                  "        r_eax = "
                  "age::engine::generated::lift_fn_1_70002000(base, r_eax, "
                  "0x00000008u);\n"
                  "        r_eax = (static_cast<u64>(r_edx) << 32) | "
                  "static_cast<u64>(r_eax);\n"
                  "        r_eax = (r_eax & 0xffffff00u) | "
                  "(static_cast<u32>(r_ecx) & 0xffu);\n"
                  "        r_eax = (r_eax & 0xffff00ffu) | "
                  "((static_cast<u32>(r_ecx) & 0xffu) << 8);\n"
                  "        f_cf = ((r_eax < r_ecx) || (f_cf && r_eax == "
                  "r_ecx));\n"
                  "}\n"
                  "}"));
}

// ---------------------------------------------------------------------------
// Labels / goto / if-goto (all 14 condition shapes).
// ---------------------------------------------------------------------------
void test_labels_goto_if_goto() {
    auto flag_e = [](FlagSlot slot) {
        return var_expr(flag_var(slot), Ty::Bool);
    };
    Function fn = make_base_function();
    fn.body.push_back(var_decl(guest_reg_var(0), Ty::U32, false,
                               int_lit(IntFormat::DecU32, 0u)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Cf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Zf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Sf), Ty::Bool, false,
                               bool_lit(false)));
    fn.body.push_back(var_decl(flag_var(FlagSlot::Of), Ty::Bool, false,
                               bool_lit(false)));

    std::vector<StmtPtr> body;
    body.push_back(goto_stmt(0x00401000u));
    body.push_back(if_goto(flag_e(FlagSlot::Cf), 0x00401001u));
    body.push_back(if_goto(unary(UnaryOp::Not, flag_e(FlagSlot::Cf)),
                           0x00401002u));
    body.push_back(if_goto(flag_e(FlagSlot::Zf), 0x00401003u));
    body.push_back(if_goto(unary(UnaryOp::Not, flag_e(FlagSlot::Zf)),
                           0x00401004u));
    body.push_back(if_goto(
        group(binary(BinaryOp::LogOr, flag_e(FlagSlot::Cf),
                     flag_e(FlagSlot::Zf))),
        0x00401005u));
    body.push_back(if_goto(
        group(binary(BinaryOp::LogAnd,
                     unary(UnaryOp::Not, flag_e(FlagSlot::Cf)),
                     unary(UnaryOp::Not, flag_e(FlagSlot::Zf)))),
        0x00401006u));
    body.push_back(if_goto(flag_e(FlagSlot::Sf), 0x00401007u));
    body.push_back(if_goto(unary(UnaryOp::Not, flag_e(FlagSlot::Sf)),
                           0x00401008u));
    body.push_back(if_goto(flag_e(FlagSlot::Of), 0x00401009u));
    body.push_back(if_goto(unary(UnaryOp::Not, flag_e(FlagSlot::Of)),
                           0x0040100au));
    body.push_back(if_goto(
        group(binary(BinaryOp::Ne, flag_e(FlagSlot::Sf),
                     flag_e(FlagSlot::Of))),
        0x0040100bu));
    body.push_back(if_goto(
        group(binary(BinaryOp::Eq, flag_e(FlagSlot::Sf),
                     flag_e(FlagSlot::Of))),
        0x0040100cu));
    body.push_back(if_goto(
        group(binary(
            BinaryOp::LogOr, flag_e(FlagSlot::Zf),
            group(binary(BinaryOp::Ne, flag_e(FlagSlot::Sf),
                         flag_e(FlagSlot::Of))))),
        0x0040100du));
    body.push_back(if_goto(
        group(binary(
            BinaryOp::LogAnd,
            unary(UnaryOp::Not, flag_e(FlagSlot::Zf)),
            group(binary(BinaryOp::Eq, flag_e(FlagSlot::Sf),
                         flag_e(FlagSlot::Of))))),
        0x0040100eu));
    body.push_back(return_stmt(var_expr(guest_reg_var(0))));
    fn.body.push_back(block(0x00401000u, std::move(body)));

    RenderedFunction out;
    EXPECT_WRITE_OK(fn, &out, "labels_goto_if_goto");
    EXPECT_EQ(out.definition,
              std::string(
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                  "    u32 r_eax = 0u;\n"
                  "    bool f_cf = false;\n"
                  "    bool f_zf = false;\n"
                  "    bool f_sf = false;\n"
                  "    bool f_of = false;\n"
                  "L_00401000:\n"
                  "{\n"
                  "        goto L_00401000;\n"
                  "        if (f_cf) goto L_00401001;\n"
                  "        if (!f_cf) goto L_00401002;\n"
                  "        if (f_zf) goto L_00401003;\n"
                  "        if (!f_zf) goto L_00401004;\n"
                  "        if ((f_cf || f_zf)) goto L_00401005;\n"
                  "        if ((!f_cf && !f_zf)) goto L_00401006;\n"
                  "        if (f_sf) goto L_00401007;\n"
                  "        if (!f_sf) goto L_00401008;\n"
                  "        if (f_of) goto L_00401009;\n"
                  "        if (!f_of) goto L_0040100a;\n"
                  "        if ((f_sf != f_of)) goto L_0040100b;\n"
                  "        if ((f_sf == f_of)) goto L_0040100c;\n"
                  "        if ((f_zf || (f_sf != f_of))) goto L_0040100d;\n"
                  "        if ((!f_zf && (f_sf == f_of))) goto L_0040100e;\n"
                  "        return r_eax;\n"
                  "}\n"
                  "}"));
}

// ---------------------------------------------------------------------------
// Comments/header lines.
// ---------------------------------------------------------------------------
void test_comments() {
    {
        Function fn = make_base_function();
        fn.header_comments.push_back(
            CommentLine{"guest fn 0x70001000 (fixture)"});
        fn.header_comments.push_back(
            CommentLine{"second line with trailing space "});
        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "header_comments");
        EXPECT_EQ(out.definition,
                  std::string(
                      "// guest fn 0x70001000 (fixture)\n"
                      "// second line with trailing space \n"
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) "
                      "{\n"
                      "}"));
        EXPECT_EQ(out.declaration,
                  std::string(
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0);"));
    }
    {
        CommentLine comment;
        comment.body = "SENTINEL";
        CHECK(comment_from_header_line("// guest fn 0x70001000 (x)",
                                       &comment));
        EXPECT_EQ(comment.body, std::string("guest fn 0x70001000 (x)"));
        comment.body = "SENTINEL";
        CHECK(!comment_from_header_line("guest fn 0x70001000 (x)",
                                        &comment));
        EXPECT_EQ(comment.body, std::string("SENTINEL"));
        CHECK(!comment_from_header_line("//", &comment));
        EXPECT_EQ(comment.body, std::string("SENTINEL"));
        CHECK(comment_from_header_line("//  two", &comment));
        EXPECT_EQ(comment.body, std::string(" two"));
        comment.body = "SENTINEL";
        CHECK(!comment_from_header_line("// x\ny", &comment));
        EXPECT_EQ(comment.body, std::string("SENTINEL"));
    }
    {
        Function fn = make_base_function();
        fn.header_comments.push_back(CommentLine{"bad\ncomment"});
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "comment_newline");
    }
}

// ---------------------------------------------------------------------------
// HostValueType -> Ty mapping and writer/host_signature_text equivalence.
// ---------------------------------------------------------------------------
void check_signature_fixture(const std::string& fn_name,
                             const HostSignature& host, Ty expected_ret) {
    Ty mapped_ret = Ty::Reserved;
    CHECK(ty_from_host_value_type(host.ret, &mapped_ret));
    CHECK(mapped_ret == expected_ret);

    FunctionSignature signature;
    BuilderError error;
    error.kind = BuildErrorKind::InvalidState;
    error.detail = "sentinel";
    CHECK(function_signature_from_host(fn_name, host, &signature, &error));
    CHECK(error.kind == BuildErrorKind::InvalidState);
    CHECK(signature.name == fn_name);
    CHECK(signature.ret.ty == expected_ret);
    CHECK(signature.params.size() == host.params.size());
    for (std::size_t i = 0;
         i < signature.params.size() && i < host.params.size(); ++i) {
        Ty mapped = Ty::Reserved;
        CHECK(ty_from_host_value_type(host.params[i].type, &mapped));
        CHECK(signature.params[i].type.ty == mapped);
        CHECK(signature.params[i].name == host.params[i].name);
    }

    Function fn;
    fn.symbol = "age::engine::generated::" + fn_name;
    fn.signature = std::move(signature);
    RenderedFunction out;
    EXPECT_WRITE_OK(fn, &out, fn_name.c_str());
    const std::string expected_signature =
        age::engine::abi::host_signature_text(fn_name, host);
    EXPECT_EQ(out.declaration, expected_signature + ";");
    EXPECT_EQ(out.definition, expected_signature + " {\n}");
}

void test_signature_equivalence() {
    HostSignature basic;
    basic.ret = HostValueType::U32;
    basic.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        hp(HostValueType::U32, "a1", HostParam::Origin::Param, 1),
    };
    check_signature_fixture("lift_fn_1_70001000", basic, Ty::U32);

    HostSignature thiscall;
    thiscall.ret = HostValueType::U32;
    thiscall.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "this_ptr", HostParam::Origin::This, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 1),
    };
    check_signature_fixture("fn_thiscall", thiscall, Ty::U32);

    HostSignature fastcall;
    fastcall.ret = HostValueType::U32;
    fastcall.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
    };
    check_signature_fixture("fn_fastcall", fastcall, Ty::U32);

    HostSignature i64;
    i64.ret = HostValueType::U64;
    i64.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
    };
    check_signature_fixture("fn_i64", i64, Ty::U64);

    HostSignature fp;
    fp.ret = HostValueType::F32;
    fp.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::F64, "d", HostParam::Origin::Param, 0),
        hp(HostValueType::F32, "f", HostParam::Origin::Param, 1),
    };
    check_signature_fixture("fn_fp", fp, Ty::F32);

    HostSignature void_sig;
    void_sig.ret = HostValueType::Void;
    void_sig.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
    };
    check_signature_fixture("fn_void", void_sig, Ty::Void);

    HostSignature f64_ret;
    f64_ret.ret = HostValueType::F64;
    f64_ret.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
    };
    check_signature_fixture("fn_f64", f64_ret, Ty::F64);

    {
        Ty out = Ty::U32;
        const HostValueType unknown = static_cast<HostValueType>(0x7f);
        CHECK(!ty_from_host_value_type(unknown, &out));
        CHECK(out == Ty::U32);

        FunctionSignature signature;
        signature.name = "SENTINEL";
        signature.ret.ty = Ty::U32;
        signature.params.push_back(ParamDecl{TypeRef{Ty::U32}, "sentinel"});
        HostSignature bad = basic;
        bad.params[1].type = unknown;
        BuilderError error;
        error.kind = BuildErrorKind::None;
        CHECK(!function_signature_from_host("fn_bad", bad, &signature,
                                            &error));
        CHECK(error.kind == BuildErrorKind::UnsupportedType);
        CHECK(signature.name == "SENTINEL");
        CHECK(signature.params.size() == 1);
        CHECK(signature.params[0].name == "sentinel");
    }
    {
        FunctionSignature signature;
        signature.name = "SENTINEL";
        FunctionSignature* const out = &signature;
        HostSignature bad = basic;
        bad.params[1].name.clear();
        BuilderError error;
        CHECK(!function_signature_from_host("fn_bad", bad, out, &error));
        CHECK(error.kind == BuildErrorKind::InvalidSignature);
        CHECK(signature.name == "SENTINEL");
        CHECK(!function_signature_from_host("", basic, out, &error));
        CHECK(error.kind == BuildErrorKind::InvalidSignature);
    }
}

// ---------------------------------------------------------------------------
// Base / Param mapping.
// ---------------------------------------------------------------------------
void test_param_base_mapping() {
    HostSignature basic;
    basic.ret = HostValueType::U32;
    basic.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        hp(HostValueType::U32, "a1", HostParam::Origin::Param, 1),
    };
    HostSignature thiscall;
    thiscall.ret = HostValueType::U32;
    thiscall.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "this_ptr", HostParam::Origin::This, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 1),
    };
    HostSignature fastcall;
    fastcall.ret = HostValueType::U32;
    fastcall.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
    };

    {
        u32 index = 0xDEADBEEFu;
        CHECK(resolve_guest_param_index(basic, 0, &index));
        CHECK(index == 1u);
        CHECK(resolve_guest_param_index(basic, 1, &index));
        CHECK(index == 2u);
        CHECK(resolve_base_param_index(basic, &index));
        CHECK(index == 0u);

        CHECK(resolve_guest_param_index(thiscall, 0, &index));
        CHECK(index == 1u);
        CHECK(resolve_guest_param_index(thiscall, 1, &index));
        CHECK(index == 2u);
        CHECK(resolve_base_param_index(thiscall, &index));
        CHECK(index == 0u);

        CHECK(resolve_guest_param_index(fastcall, 0, &index));
        CHECK(index == 1u);
        CHECK(resolve_base_param_index(fastcall, &index));
        CHECK(index == 0u);

        BuilderError error;
        error.kind = BuildErrorKind::InvalidState;
        error.detail = "sentinel";
        VarId var;
        CHECK(param_var_for_guest(basic, 0, &var, &error));
        CHECK(var.kind == VarKind::Param);
        CHECK(var.index == 1u);
        CHECK(error.kind == BuildErrorKind::InvalidState);
        CHECK(base_var_for_host(basic, &var, &error));
        CHECK(var.kind == VarKind::Base);
        CHECK(var.index == 0u);
    }

    // Base is not always index 0: resolve it by Origin::Base and render the
    // name at that signature position.
    {
        HostSignature reordered;
        reordered.ret = HostValueType::U32;
        reordered.params = {
            hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
            hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
            hp(HostValueType::U32, "a1", HostParam::Origin::Param, 1),
        };
        u32 base_index = 0xDEADBEEFu;
        CHECK(resolve_base_param_index(reordered, &base_index));
        CHECK(base_index == 1u);
        u32 guest_index = 0xDEADBEEFu;
        CHECK(resolve_guest_param_index(reordered, 0, &guest_index));
        CHECK(guest_index == 0u);
        CHECK(resolve_guest_param_index(reordered, 1, &guest_index));
        CHECK(guest_index == 2u);

        BuilderError error;
        VarId base_var;
        CHECK(base_var_for_host(reordered, &base_var, &error));
        CHECK(base_var.kind == VarKind::Base);
        CHECK(base_var.index == 1u);
        VarId p0;
        VarId p1;
        CHECK(param_var_for_guest(reordered, 0, &p0, &error));
        CHECK(param_var_for_guest(reordered, 1, &p1, &error));
        CHECK(p0.kind == VarKind::Param && p0.index == 0u);
        CHECK(p1.kind == VarKind::Param && p1.index == 2u);

        FunctionSignature signature;
        CHECK(function_signature_from_host("fn_reordered", reordered,
                                           &signature, nullptr));
        Function fn;
        fn.symbol = "age::engine::generated::fn_reordered";
        fn.signature = std::move(signature);
        fn.body.push_back(var_decl(guest_reg_var(0), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        std::vector<StmtPtr> body;
        body.push_back(assign(guest_reg_var(0), var_expr(p0)));
        body.push_back(assign(guest_reg_var(0), var_expr(base_var)));
        body.push_back(assign(guest_reg_var(0), var_expr(p1)));
        fn.body.push_back(block(0x1000u, std::move(body)));
        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "reordered_base");
        EXPECT_EQ(out.definition,
                  std::string(
                      "u32 fn_reordered(u32 a0, std::uint8_t* base, u32 a1) "
                      "{\n"
                      "    u32 r_eax = 0u;\n"
                      "L_00001000:\n"
                      "{\n"
                      "        r_eax = a0;\n"
                      "        r_eax = base;\n"
                      "        r_eax = a1;\n"
                      "}\n"
                      "}"));
    }

    // Legacy fallback: guest_index + 1 when no HostParam matches.
    {
        HostSignature fallback;
        fallback.ret = HostValueType::U32;
        fallback.params = {
            hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
            hp(HostValueType::U32, "a0", HostParam::Origin::Param, 5),
        };
        u32 index = 0xDEADBEEFu;
        CHECK(resolve_guest_param_index(fallback, 0, &index));
        CHECK(index == 1u);
        index = 0xDEADBEEFu;
        CHECK(!resolve_guest_param_index(fallback, 1, &index));
        CHECK(index == 0xDEADBEEFu);

        VarId var = temp_var(77);
        BuilderError error;
        error.kind = BuildErrorKind::None;
        CHECK(!param_var_for_guest(fallback, 1, &var, &error));
        CHECK(error.kind == BuildErrorKind::UnmappedParam);
        CHECK(var.kind == VarKind::Temp);
        CHECK(var.index == 77u);
    }

    // Missing / duplicate Base fail closed.
    {
        HostSignature no_base;
        no_base.ret = HostValueType::U32;
        no_base.params = {
            hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        };
        u32 index = 0xDEADBEEFu;
        CHECK(!resolve_base_param_index(no_base, &index));
        CHECK(index == 0xDEADBEEFu);

        VarId var = temp_var(5);
        BuilderError error;
        error.kind = BuildErrorKind::None;
        CHECK(!base_var_for_host(no_base, &var, &error));
        CHECK(error.kind == BuildErrorKind::MissingBase);
        CHECK(var.kind == VarKind::Temp);
        CHECK(var.index == 5u);

        FunctionSignature signature;
        signature.name = "SENTINEL";
        signature.ret.ty = Ty::U32;
        signature.params.push_back(ParamDecl{TypeRef{Ty::U32}, "x"});
        error.kind = BuildErrorKind::None;
        CHECK(!function_signature_from_host("fn", no_base, &signature,
                                            &error));
        CHECK(error.kind == BuildErrorKind::MissingBase);
        CHECK(signature.name == "SENTINEL");
        CHECK(signature.params.size() == 1);

        HostSignature double_base = basic;
        double_base.params.push_back(
            hp(HostValueType::Ptr, "base2", HostParam::Origin::Base, 0));
        error.kind = BuildErrorKind::None;
        CHECK(!function_signature_from_host("fn", double_base, &signature,
                                            &error));
        CHECK(error.kind == BuildErrorKind::InvalidSignature);
        CHECK(signature.name == "SENTINEL");
    }
}

// ---------------------------------------------------------------------------
// Builder foundation.
// ---------------------------------------------------------------------------
void test_function_builder() {
    HostSignature host;
    host.ret = HostValueType::U32;
    host.params = {
        hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
        hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        hp(HostValueType::U32, "a1", HostParam::Origin::Param, 1),
    };
    FunctionBuilder builder;
    BuilderError error;
    error.kind = BuildErrorKind::InvalidState;
    error.detail = "sentinel";
    CHECK(builder.init("age::engine::generated::lift_fn_1_70001000",
                       "lift_fn_1_70001000", host, &error));
    CHECK(error.kind == BuildErrorKind::InvalidState);
    CHECK(builder.initialized());
    CHECK(builder.function().symbol ==
          "age::engine::generated::lift_fn_1_70001000");
    CHECK(builder.function().signature.params.size() == 3);

    CHECK(builder.add_header_comment(
        CommentLine{"guest fn 0x70001000 (builder fixture)"}, &error));
    CHECK(builder.add_top_level_decl(
        guest_reg_var(0), Ty::U32, false,
        int_lit(IntFormat::DecU32, 0u), &error));
    CHECK(builder.add_top_level_decl(
        flag_var(FlagSlot::Cf), Ty::Bool, false, bool_lit(false), &error));
    CHECK(builder.begin_block(0x70001000u, &error));
    CHECK(!builder.begin_block(0x70001001u, &error));
    CHECK(error.kind == BuildErrorKind::InvalidState);
    CHECK(!builder.add_top_level_decl(
        guest_reg_var(1), Ty::U32, false,
        int_lit(IntFormat::DecU32, 0u), &error));
    CHECK(error.kind == BuildErrorKind::InvalidState);

    VarId param_var;
    error.kind = BuildErrorKind::InvalidState;
    error.detail = "sentinel";
    CHECK(builder.guest_param_var(0, &param_var, &error));
    CHECK(error.kind == BuildErrorKind::InvalidState);
    CHECK(param_var.kind == VarKind::Param && param_var.index == 1u);
    VarId base_var;
    CHECK(builder.base_var(&base_var, &error));
    CHECK(base_var.kind == VarKind::Base && base_var.index == 0u);

    CHECK(builder.add_stmt(
        assign(guest_reg_var(0), var_expr(param_var)), &error));
    CHECK(builder.add_stmt(
        assign(guest_reg_var(0), var_expr(base_var)), &error));
    VarId t0;
    CHECK(builder.add_const_temp(int_lit(IntFormat::HexFixed8U32, 8u), &t0,
                                 &error));
    CHECK(t0.kind == VarKind::Temp && t0.index == 0u);
    CHECK(builder.add_stmt(
        assign(guest_reg_var(0),
               group(binary(BinaryOp::Add, var_expr(guest_reg_var(0)),
                            var_expr(t0)))),
        &error));
    CHECK(builder.add_stmt(return_stmt(var_expr(guest_reg_var(0))), &error));
    CHECK(builder.end_block(&error));
    CHECK(!builder.end_block(&error));
    CHECK(error.kind == BuildErrorKind::InvalidState);

    CHECK(builder.begin_block(0x70001010u, &error));
    VarId t1;
    CHECK(builder.add_const_temp(int_lit(IntFormat::DecU32, 1u), &t1,
                                 &error));
    CHECK(t1.kind == VarKind::Temp && t1.index == 1u);
    CHECK(builder.add_stmt(return_stmt(var_expr(t1)), &error));
    CHECK(builder.end_block(&error));

    {
        // Once a block has been opened, the top-level declaration region is
        // closed even after the block ends.
        const std::size_t body_before = builder.function().body.size();
        error.kind = BuildErrorKind::None;
        error.detail = "sentinel";
        CHECK(!builder.add_top_level_decl(
            guest_reg_var(2), Ty::U32, false,
            int_lit(IntFormat::DecU32, 0u), &error));
        CHECK(error.kind == BuildErrorKind::InvalidState);
        CHECK(builder.function().body.size() == body_before);
    }

    RenderedFunction out;
    EXPECT_WRITE_OK(builder.function(), &out, "builder_function");
    EXPECT_EQ(out.declaration,
              std::string(
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 "
                  "a1);"));
    EXPECT_EQ(out.definition,
              std::string(
                  "// guest fn 0x70001000 (builder fixture)\n"
                  "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 "
                  "a1) {\n"
                  "    u32 r_eax = 0u;\n"
                  "    bool f_cf = false;\n"
                  "L_70001000:\n"
                  "{\n"
                  "        r_eax = a0;\n"
                  "        r_eax = base;\n"
                  "        const u32 t0 = 0x00000008u;\n"
                  "        r_eax = (r_eax + t0);\n"
                  "        return r_eax;\n"
                  "}\n"
                  "L_70001010:\n"
                  "{\n"
                  "        const u32 t1 = 1u;\n"
                  "        return t1;\n"
                  "}\n"
                  "}"));

    {
        // Unmapped guest index fails closed and leaves the error/out intact.
        VarId out_var = temp_var(9);
        error.kind = BuildErrorKind::None;
        CHECK(!builder.guest_param_var(5, &out_var, &error));
        CHECK(error.kind == BuildErrorKind::UnmappedParam);
        CHECK(out_var.kind == VarKind::Temp && out_var.index == 9u);

        // add_const_temp null initializer fails closed and leaves *out.
        VarId temp_out = temp_var(11);
        error.kind = BuildErrorKind::InvalidState;
        error.detail = "sentinel";
        CHECK(!builder.add_const_temp(nullptr, &temp_out, &error));
        CHECK(error.kind == BuildErrorKind::InvalidState);
        CHECK(temp_out.kind == VarKind::Temp && temp_out.index == 11u);

        const std::size_t comments_before =
            builder.function().header_comments.size();
        CHECK(!builder.add_header_comment(CommentLine{"bad\nline"}, &error));
        CHECK(error.kind == BuildErrorKind::InvalidComment);
        CHECK(builder.function().header_comments.size() == comments_before);

        CHECK(!builder.add_stmt(nullptr, &error));
        CHECK(error.kind == BuildErrorKind::InvalidState);

        // Failed init into an already initialized builder leaves it untouched.
        HostSignature no_base;
        no_base.ret = HostValueType::U32;
        no_base.params = {
            hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        };
        const std::string old_symbol = builder.function().symbol;
        CHECK(!builder.init("other_symbol", "other_name", no_base, &error));
        CHECK(error.kind == BuildErrorKind::MissingBase);
        CHECK(builder.initialized());
        CHECK(builder.function().symbol == old_symbol);
    }

    {
        FunctionBuilder fresh;
        BuilderError init_error;
        HostSignature no_base;
        no_base.ret = HostValueType::U32;
        no_base.params = {
            hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        };
        CHECK(!fresh.init("sym", "fn", no_base, &init_error));
        CHECK(init_error.kind == BuildErrorKind::MissingBase);
        CHECK(!fresh.initialized());
        CHECK(!fresh.init("", "fn", host, &init_error));
        CHECK(init_error.kind == BuildErrorKind::InvalidSignature);
        CHECK(!fresh.initialized());
        VarId out_var;
        CHECK(!fresh.guest_param_var(0, &out_var, &init_error));
        CHECK(init_error.kind == BuildErrorKind::InvalidState);
        CHECK(!fresh.add_header_comment(CommentLine{"x"}, &init_error));
        CHECK(init_error.kind == BuildErrorKind::InvalidState);
    }
}

// ---------------------------------------------------------------------------
// Reserved nodes / invalid shapes fail closed; *out stays untouched.
// ---------------------------------------------------------------------------
void test_reserved_fail_closed() {
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = HostCallStmt{"host::call", {}};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode, "HostCallStmt");
    }
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        SwitchStmt sw;
        stmt->node = std::move(sw);
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode, "SwitchStmt");
    }
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        TryCatchStmt tc;
        stmt->node = std::move(tc);
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode,
                          "TryCatchStmt");
    }
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = GuardStmt{};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode, "GuardStmt");
    }
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        ThrowStmt throw_stmt;
        throw_stmt.value = int_lit(IntFormat::DecU32, 0u);
        stmt->node = std::move(throw_stmt);
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode, "ThrowStmt");
    }
    {
        Function fn = make_base_function();
        ExprPtr expr = std::make_unique<Expr>();
        CallExpr call;
        call.callee = CallExpr::Callee::HostSymbol;
        call.symbol = "host::call";
        expr->type = Ty::U32;
        expr->node = std::move(call);
        fn.body.push_back(assign(guest_reg_var(0), std::move(expr)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedCallee,
                          "HostSymbol");
    }
    {
        Function fn = make_base_function();
        ExprPtr expr = std::make_unique<Expr>();
        CallExpr call;
        call.callee = CallExpr::Callee::Helper;
        call.helper = static_cast<HelperId>(0x7f);
        expr->type = Ty::U32;
        expr->node = std::move(call);
        fn.body.push_back(assign(guest_reg_var(0), std::move(expr)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedHelper,
                          "unknown_helper");
    }
    {
        Function fn = make_base_function();
        ExprPtr expr = std::make_unique<Expr>();
        CallExpr call;
        call.callee = static_cast<CallExpr::Callee>(0x7f);
        expr->type = Ty::U32;
        expr->node = std::move(call);
        fn.body.push_back(assign(guest_reg_var(0), std::move(expr)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedCallee,
                          "unknown_callee");
    }
    {
        Function fn = make_base_function();
        ExprPtr expr = std::make_unique<Expr>();
        CallExpr call;
        call.callee = CallExpr::Callee::DirectSymbol;
        call.symbol.clear();
        expr->type = Ty::U32;
        expr->node = std::move(call);
        fn.body.push_back(assign(guest_reg_var(0), std::move(expr)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedCallee,
                          "empty_direct_symbol");
    }
    {
        Function fn = make_base_function();
        fn.attrs.is_noexcept = true;
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedAttrs, "noexcept");
        fn.attrs.is_noexcept = false;
        fn.attrs.is_noreturn = true;
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedAttrs, "noreturn");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(assign(guest_reg_var(0),
                                 int_lit(static_cast<IntFormat>(0x7f), 1u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode,
                          "unknown_int_format");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(assign(
            guest_reg_var(0),
            unary(static_cast<UnaryOp>(0x7f), var_expr(guest_reg_var(0)))));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode,
                          "unknown_unary_op");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(assign(
            guest_reg_var(0),
            binary(static_cast<BinaryOp>(0x7f), var_expr(guest_reg_var(0)),
                   var_expr(guest_reg_var(1)))));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedNode,
                          "unknown_binary_op");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(guest_reg_var(8), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidVar, "gpr_out_of_range");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(saved_slot_var(8), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidVar,
                          "saved_gpr_out_of_range");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(
            flag_var(static_cast<FlagSlot>(0x7f)), Ty::Bool, false,
            bool_lit(false)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidVar,
                          "unknown_flag_slot");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(param_at(99), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidVar,
                          "param_index_out_of_range");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(base_at(99), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidVar,
                          "base_index_out_of_range");
    }
    {
        Function fn = make_base_function();
        VarId bad;
        bad.kind = static_cast<VarKind>(0x7f);
        fn.body.push_back(var_decl(bad, Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidVar,
                          "unknown_var_kind");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(assign(guest_reg_var(0), nullptr));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "null_expression");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(nullptr);
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "null_statement");
    }
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(temp_var(0), Ty::Reserved, true,
                                   int_lit(IntFormat::DecU32, 0u)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedType,
                          "reserved_decl_type");
    }
    {
        Function fn = make_base_function();
        fn.symbol.clear();
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "empty_symbol");
    }
    {
        Function fn = make_base_function();
        fn.signature.name.clear();
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "empty_function_name");
    }
    {
        Function fn = make_base_function();
        fn.signature.params[1].name.clear();
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "empty_param_name");
    }
}

// ---------------------------------------------------------------------------
// Helper context whitelist: HelperCallStmt (void MemWr32 statement) vs value
// helpers in CallExpr; builder and writer both fail closed on invalid helper,
// arity or null arguments.
// ---------------------------------------------------------------------------
void test_helper_call_stmt() {
    auto make_args = []() {
        std::vector<ExprPtr> args;
        args.push_back(var_expr(base_at(0)));
        args.push_back(var_expr(guest_reg_var(1)));
        args.push_back(int_lit(IntFormat::HexFixed8U32, 0x8u));
        return args;
    };
    // Positive: the writer renders the void helper statement.
    {
        Function fn = make_base_function();
        StmtPtr stmt = helper_call_stmt(HelperId::MemWr32, make_args());
        CHECK(stmt != nullptr);
        if (stmt) {
            fn.body.push_back(std::move(stmt));
        }
        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "helper_call_stmt_wr32");
        EXPECT_EQ(out.definition,
                  std::string(
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                      "    age::engine::mem::wr32(base, r_ecx, 0x00000008u);\n"
                      "}"));
    }
    // Builder whitelist: expressions only take value helpers, statements only
    // take MemWr32 with exactly three non-null args.
    {
        CHECK(helper_call(HelperId::MemWr32, make_args()) == nullptr);
        CHECK(helper_call(static_cast<HelperId>(0x7f), make_args()) ==
              nullptr);
        CHECK(helper_call(HelperId::MemRd32, make_args()) != nullptr);
        CHECK(helper_call(HelperId::MemRd8, make_args()) != nullptr);
        CHECK(helper_call_stmt(HelperId::MemRd32, make_args()) == nullptr);
        CHECK(helper_call_stmt(HelperId::MemRd8, make_args()) == nullptr);
        CHECK(helper_call_stmt(HelperId::MemWr32, {}) == nullptr);
        {
            std::vector<ExprPtr> two = make_args();
            two.pop_back();
            CHECK(helper_call_stmt(HelperId::MemWr32, std::move(two)) ==
                  nullptr);
        }
        {
            std::vector<ExprPtr> four = make_args();
            four.push_back(int_lit(IntFormat::DecU32, 0u));
            CHECK(helper_call_stmt(HelperId::MemWr32, std::move(four)) ==
                  nullptr);
        }
        {
            std::vector<ExprPtr> with_null = make_args();
            with_null[1] = nullptr;
            CHECK(helper_call_stmt(HelperId::MemWr32, std::move(with_null)) ==
                  nullptr);
        }
        // A valid statement is accepted by a FunctionBuilder.
        HostSignature host;
        host.ret = HostValueType::U32;
        host.params = {
            hp(HostValueType::Ptr, "base", HostParam::Origin::Base, 0),
            hp(HostValueType::U32, "a0", HostParam::Origin::Param, 0),
        };
        FunctionBuilder builder;
        BuilderError error;
        CHECK(builder.init("age::engine::generated::lift_fn_1_70001000",
                           "lift_fn_1_70001000", host, &error));
        StmtPtr stmt = helper_call_stmt(HelperId::MemWr32, make_args());
        CHECK(stmt != nullptr);
        CHECK(builder.add_stmt(std::move(stmt), &error));
    }
    // Writer whitelist: HelperCallStmt with a value helper fails closed.
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = HelperCallStmt{HelperId::MemRd32, make_args()};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedHelper,
                          "stmt_helper_rd32");
    }
    {
        Function fn = make_base_function();
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = HelperCallStmt{HelperId::MemRd8, make_args()};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedHelper,
                          "stmt_helper_rd8");
    }
    // Writer whitelist: wrong arity or a null argument is invalid.
    {
        Function fn = make_base_function();
        std::vector<ExprPtr> args = make_args();
        args.pop_back();
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = HelperCallStmt{HelperId::MemWr32, std::move(args)};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "stmt_helper_two_args");
    }
    {
        Function fn = make_base_function();
        std::vector<ExprPtr> args = make_args();
        args.push_back(int_lit(IntFormat::DecU32, 0u));
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = HelperCallStmt{HelperId::MemWr32, std::move(args)};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "stmt_helper_four_args");
    }
    {
        Function fn = make_base_function();
        std::vector<ExprPtr> args = make_args();
        args[1] = nullptr;
        StmtPtr stmt = std::make_unique<Stmt>();
        stmt->node = HelperCallStmt{HelperId::MemWr32, std::move(args)};
        fn.body.push_back(std::move(stmt));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::InvalidFunction,
                          "stmt_helper_null_arg");
    }
    // CallExpr{MemWr32} must never be rendered as a U32 value expression.
    {
        Function fn = make_base_function();
        ExprPtr expr = std::make_unique<Expr>();
        CallExpr call;
        call.callee = CallExpr::Callee::Helper;
        call.helper = HelperId::MemWr32;
        call.args = make_args();
        expr->type = Ty::U32;
        expr->node = std::move(call);
        fn.body.push_back(assign(guest_reg_var(0), std::move(expr)));
        EXPECT_WRITE_FAIL(fn, WriteErrorKind::UnsupportedHelper,
                          "expr_helper_wr32");
    }
}

// ---------------------------------------------------------------------------
// Exact CfgEmitter output patterns that the R0 baseline does not reach.
// ---------------------------------------------------------------------------
void test_cfg_emitter_output_patterns() {
    // f_of nested mask formula.
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(flag_var(FlagSlot::Of), Ty::Bool, false,
                                   bool_lit(false)));
        std::vector<StmtPtr> body;
        body.push_back(var_decl(
            temp_var(0), Ty::U32, true,
            group(binary(BinaryOp::Sub, var_expr(guest_reg_var(0)),
                         var_expr(guest_reg_var(1))))));
        ExprPtr lhs_xor = group(binary(
            BinaryOp::BitXor, var_expr(guest_reg_var(0)),
            var_expr(guest_reg_var(1))));
        ExprPtr rhs_xor = group(binary(
            BinaryOp::BitXor, var_expr(guest_reg_var(0)),
            var_expr(temp_var(0))));
        ExprPtr inner = group(binary(BinaryOp::BitAnd, std::move(lhs_xor),
                                     std::move(rhs_xor)));
        ExprPtr masked = group(binary(
            BinaryOp::BitAnd, std::move(inner),
            int_lit(IntFormat::HexU32, 0x80000000u)));
        body.push_back(assign(
            flag_var(FlagSlot::Of),
            group(binary(BinaryOp::Ne, std::move(masked),
                         int_lit(IntFormat::DecU32, 0u)))));
        fn.body.push_back(block(0x70001000u, std::move(body)));

        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "f_of_nested_mask");
        EXPECT_EQ(out.definition,
                  std::string(
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                      "    bool f_of = false;\n"
                      "L_70001000:\n"
                      "{\n"
                      "        const u32 t0 = (r_eax - r_ecx);\n"
                      "        f_of = ((((r_eax ^ r_ecx) & (r_eax ^ t0)) & "
                      "0x80000000u) != 0u);\n"
                      "}\n"
                      "}"));
    }
    // 8-bit register read masks (low and high byte).
    {
        Function fn = make_base_function();
        std::vector<StmtPtr> body;
        body.push_back(assign(
            guest_reg_var(0),
            group(binary(BinaryOp::BitAnd, var_expr(guest_reg_var(1)),
                         int_lit(IntFormat::HexU32, 0xffu)))));
        body.push_back(assign(
            guest_reg_var(0),
            group(binary(
                BinaryOp::BitAnd,
                group(binary(BinaryOp::Shr, var_expr(guest_reg_var(1)),
                             int_lit(IntFormat::Dec, 8u))),
                int_lit(IntFormat::HexU32, 0xffu)))));
        fn.body.push_back(block(0x70001000u, std::move(body)));

        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "reg8_read_masks");
        EXPECT_EQ(out.definition,
                  std::string(
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                      "L_70001000:\n"
                      "{\n"
                      "        r_eax = (r_ecx & 0xffu);\n"
                      "        r_eax = ((r_ecx >> 8) & 0xffu);\n"
                      "}\n"
                      "}"));
    }
    // local_mN / local_pN writes (32-bit and 8-bit).
    {
        Function fn = make_base_function();
        fn.body.push_back(var_decl(local_slot_var(-4), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        fn.body.push_back(var_decl(local_slot_var(4), Ty::U32, false,
                                   int_lit(IntFormat::DecU32, 0u)));
        std::vector<StmtPtr> body;
        body.push_back(assign(local_slot_var(-4),
                              var_expr(guest_reg_var(0))));
        body.push_back(assign(local_slot_var(4),
                              var_expr(guest_reg_var(1))));
        body.push_back(assign(
            local_slot_var(-4),
            binary(
                BinaryOp::BitOr,
                group(binary(BinaryOp::BitAnd,
                             var_expr(local_slot_var(-4)),
                             int_lit(IntFormat::HexU32, 0xffffff00u))),
                group(binary(BinaryOp::BitAnd,
                             cast(Ty::U32, var_expr(guest_reg_var(1))),
                             int_lit(IntFormat::HexU32, 0xffu))))));
        body.push_back(assign(
            local_slot_var(4),
            binary(
                BinaryOp::BitOr,
                group(binary(BinaryOp::BitAnd,
                             var_expr(local_slot_var(4)),
                             int_lit(IntFormat::HexU32, 0xffff00ffu))),
                group(binary(
                    BinaryOp::Shl,
                    group(binary(BinaryOp::BitAnd,
                                 cast(Ty::U32, var_expr(guest_reg_var(1))),
                                 int_lit(IntFormat::HexU32, 0xffu))),
                    int_lit(IntFormat::Dec, 8u))))));
        fn.body.push_back(block(0x70001000u, std::move(body)));

        RenderedFunction out;
        EXPECT_WRITE_OK(fn, &out, "local_slot_writes");
        EXPECT_EQ(out.definition,
                  std::string(
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
                      "    u32 local_m4 = 0u;\n"
                      "    u32 local_p4 = 0u;\n"
                      "L_70001000:\n"
                      "{\n"
                      "        local_m4 = r_eax;\n"
                      "        local_p4 = r_ecx;\n"
                      "        local_m4 = (local_m4 & 0xffffff00u) | "
                      "(static_cast<u32>(r_ecx) & 0xffu);\n"
                      "        local_p4 = (local_p4 & 0xffff00ffu) | "
                      "((static_cast<u32>(r_ecx) & 0xffu) << 8);\n"
                      "}\n"
                      "}"));
    }
}

}  // namespace

int main() {
    test_types_and_signatures();
    test_int_literals();
    test_variables();
    test_blocks_layout();
    test_expressions();
    test_labels_goto_if_goto();
    test_comments();
    test_signature_equivalence();
    test_param_base_mapping();
    test_function_builder();
    test_reserved_fail_closed();
    test_helper_call_stmt();
    test_cfg_emitter_output_patterns();

    if (g_failures != 0) {
        std::fprintf(stderr, "out_model_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "out_model_probe: OK (%d checks; R1 output model/writer/builder "
        "contract)\n",
        g_checks);
    return 0;
}
