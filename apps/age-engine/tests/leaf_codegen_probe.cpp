// Module 03 S1a probe: V1 leaf function (explicit ABI) -> SSA low-level C++.
//
// All inputs are synthetic explicit FunctionEntry/GuestAbi/CodeRange values and
// hand-written x86-32 byte sequences. Expected SSA/definition text and
// diagnostics are derived from the V1 closed table, the Intel SDM, and
// src/codegen/leaf_codegen.h, never from the game, saves, corpus listings, or
// the old emulator. No generated source is compiled by this probe (module 12
// owns the host build); lexical/SSA/diagnostics properties are checked here.

#include "abi/abi_model.h"
#include "codegen/classify.h"
#include "codegen/leaf_codegen.h"
#include "core/div_helper.h"

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace abi = age::engine::abi;
namespace codegen = age::engine::codegen;

using age::engine::Diagnostic;
using age::engine::ModuleId;
using age::engine::guest_ea;
using age::engine::u8;
using codegen::LeafCodegenResult;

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

constexpr ModuleId kModule = 3;
constexpr guest_ea kEa = 0x401000;

const char* kCodeUndef = codegen::kDiagCodeUndefValueUse;      // gen.undef_value_use
const char* kCodeAbi = codegen::kDiagCodeAbiMissing;           // gen.abi_missing
const char* kCodeLayout = codegen::kDiagCodeLayoutMismatch;    // gen.layout_mismatch
const char* kCodeForm = codegen::kDiagCodeFormUnsupported;     // gen.form_unsupported
const char* kCodeEsp = codegen::kDiagCodeEspUnsupported;        // gen.esp_unsupported
const char* kCodeDecode = codegen::kDiagCodeDecodeError;       // gen.decode_error
const char* kCodeOpUnclassified = codegen::kDiagCodeOpUnclassified;

abi::GuestAbi leaf_abi() {
    abi::GuestAbi abi;
    abi.id = 1;
    abi.arg_area_mode = abi::ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = 0;
    abi.ret.kind = abi::RetKind::I32;
    abi.ret.value_cls = abi::AbiClass::I32;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = abi::CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = abi::RegSet::of(abi::Reg::EAX);
    return abi;
}

abi::GuestAbi v2_abi() {
    abi::GuestAbi abi;
    abi.id = 1;
    abi.arg_area_mode = abi::ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = 2;
    for (std::size_t i = 0; i < 2; ++i) {
        abi::GuestParam p;
        p.index = static_cast<unsigned short>(i);
        p.cls = abi::AbiClass::I32;
        p.size = 4;
        p.loc.kind = abi::Location::Kind::Stack;
        p.loc.stack_off = static_cast<unsigned short>(i * 4);
        p.loc.size = 4;
        p.is_this = false;
        abi.params.push_back(p);
    }
    abi.ret.kind = abi::RetKind::I32;
    abi.ret.value_cls = abi::AbiClass::I32;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = abi::CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
    return abi;
}

abi::GuestAbi v2_memory_one_abi() {
    abi::GuestAbi abi = v2_abi();
    abi.params_count = 1;
    abi.params.resize(1);
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
    return abi;
}

abi::GuestAbi v2_flag_abi() {
    abi::GuestAbi abi = v2_abi();
    abi.writes = abi::RegSet::of(abi::Reg::EAX)
                     .with(abi::Reg::ECX)
                     .with(abi::Reg::EDX);
    return abi;
}

abi::GuestAbi v2_i64_abi() {
    abi::GuestAbi abi = v2_abi();
    abi.params_count = 1;
    abi.params.resize(1);
    abi.ret.kind = abi::RetKind::I64;
    abi.ret.value_cls = abi::AbiClass::I64;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
    abi.ret.width_bits = 64;
    abi.writes = abi::RegSet::of(abi::Reg::EAX)
                     .with(abi::Reg::ECX)
                     .with(abi::Reg::EDX);
    return abi;
}

abi::GuestAbi v2_shift_abi() {
    abi::GuestAbi abi = v2_abi();
    abi.params_count = 1;
    abi.params.resize(1);
    abi.writes = abi::RegSet::of(abi::Reg::EAX)
                     .with(abi::Reg::ECX)
                     .with(abi::Reg::EDX);
    return abi;
}

abi::GuestAbi v2_write_abi() {
    abi::GuestAbi abi = v2_shift_abi();
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
    return abi;
}

abi::GuestAbi v2_write_read_abi() {
    abi::GuestAbi abi = v2_flag_abi();
    abi.cleanup.owner = abi::CleanupOwner::Callee;
    abi.cleanup.ret_imm_bytes = 8;
    return abi;
}

abi::GuestAbi v2_this_abi() {
    abi::GuestAbi abi = v2_write_read_abi();
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
    abi.this_unused = false;
    abi.this_loc.kind = abi::Location::Kind::Reg;
    abi.this_loc.reg = abi::Reg::ECX;
    abi.this_loc.reg_hi = abi::Reg::NONE;
    abi.this_loc.reg_width = 32;
    abi.this_loc.stack_off = 0;
    abi.this_loc.size = 4;
    // Design 02 §2.4.3/§4.1: the ECX this is GuestAbi.params[0]
    // (is_this=true, Register ECX); the two stack params are params[1]/[2].
    abi.params_count = 3;
    abi.params.clear();
    abi::GuestParam this_param;
    this_param.index = 0;
    this_param.cls = abi::AbiClass::I32;
    this_param.size = 4;
    this_param.loc.kind = abi::Location::Kind::Reg;
    this_param.loc.reg = abi::Reg::ECX;
    this_param.loc.reg_hi = abi::Reg::NONE;
    this_param.loc.reg_width = 32;
    this_param.loc.stack_off = 0;
    this_param.loc.size = 4;
    this_param.is_this = true;
    abi.params.push_back(this_param);
    for (std::size_t i = 0; i < 2; ++i) {
        abi::GuestParam param;
        param.index = static_cast<unsigned short>(i + 1);
        param.cls = abi::AbiClass::I32;
        param.size = 4;
        param.loc.kind = abi::Location::Kind::Stack;
        param.loc.reg = abi::Reg::NONE;
        param.loc.reg_hi = abi::Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = static_cast<unsigned short>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        abi.params.push_back(param);
    }
    return abi;
}

abi::GuestAbi v2_fastcall_abi() {
    abi::GuestAbi abi = v2_abi();
    abi.params_count = 1;
    abi.params.clear();
    abi::GuestParam param;
    param.index = 0;
    param.cls = abi::AbiClass::I32;
    param.size = 4;
    param.loc.kind = abi::Location::Kind::Reg;
    param.loc.reg = abi::Reg::ECX;
    param.loc.reg_hi = abi::Reg::NONE;
    param.loc.reg_width = 32;
    param.loc.stack_off = 0;
    param.loc.size = 4;
    param.is_this = false;
    abi.params.push_back(param);
    abi.this_loc = abi::Location{};
    abi.this_unused = false;
    abi.cleanup.owner = abi::CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = abi::RegSet::of(abi::Reg::EAX)
                     .with(abi::Reg::ECX)
                     .with(abi::Reg::EDX);
    return abi;
}

abi::GuestAbi v2_fp_abi() {
    abi::GuestAbi abi = v2_abi();
    abi.params_count = 1;
    abi.params.resize(1);
    abi.ret.kind = abi::RetKind::F64;
    abi.ret.value_cls = abi::AbiClass::F64;
    abi.ret.regs = abi::RegSet::of(abi::Reg::ST0);
    abi.ret.width_bits = 64;
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ST0);
    return abi;
}

abi::FunctionEntry make_entry(guest_ea ea, std::size_t code_size,
                              const abi::GuestAbi& abi) {
    abi::FunctionEntry entry;
    entry.id = 1;
    entry.ea = ea;
    entry.module = kModule;
    entry.rva = ea >= 0x400000u ? ea - 0x400000u : 0u;
    entry.guest_fn32 = ea;
    entry.kind = abi::FnKind::GuestFunction;
    entry.is_root = true;
    entry.callable = true;
    entry.abi = abi;
    entry.abi_id = abi.id;
    abi::CodeRange range;
    range.begin = ea;
    range.end = static_cast<guest_ea>(ea + code_size);
    range.module = kModule;
    range.role = abi::RangeRole::NormalBody;
    entry.ranges.push_back(range);
    return entry;
}

bool call_generate(const abi::FunctionEntry& entry,
                   std::initializer_list<u8> bytes, guest_ea code_base,
                   LeafCodegenResult* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_leaf_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult sentinel_result() {
    return LeafCodegenResult{"sentinel.symbol", "sentinel.declaration",
                             "sentinel.definition"};
}

LeafCodegenResult expect_ok(const char* label,
                            const abi::FunctionEntry& entry,
                            std::initializer_list<u8> bytes,
                            guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected success, got code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    // On success the diagnostic is left untouched.
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    // Failure sentinel must have been replaced by a real result.
    CHECK(out.symbol != "sentinel.symbol");
    CHECK(out.declaration != "sentinel.declaration");
    CHECK(out.definition != "sentinel.definition");
    return out;
}

Diagnostic expect_failure(const char* label,
                          const abi::FunctionEntry& entry,
                          std::initializer_list<u8> bytes, guest_ea code_base,
                          const char* expected_code,
                          std::optional<guest_ea> expected_insn_ea,
                          const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected failure code=%s, but generation "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    // Failure must not leave partial snippets.
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value()
                         ? diagnostic.form->c_str()
                         : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value());
    if (diagnostic.form.has_value()) {
        CHECK(!diagnostic.form->empty());
    }
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_basic_value_chain() {
    const abi::FunctionEntry entry = make_entry(kEa, 9, leaf_abi());
    // mov eax,7 ; add eax,8 ; ret
    const LeafCodegenResult result =
        expect_ok("mov eax,7; add eax,8; ret", entry,
                  {0xB8, 0x07, 0x00, 0x00, 0x00, 0x83, 0xC0, 0x08, 0xC3}, kEa);

    CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
    CHECK(result.declaration ==
          "u32 lift_fn_3_00401000(std::uint8_t* base);");
    const std::string expected =
        "// guest fn 0x00401000\n"
        "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
        "    const u32 v0 = 0x00000007u;\n"
        "    const u32 v1 = (v0 + 0x00000008u);\n"
        "    return v1;\n"
        "}";
    CHECK(result.definition == expected);

    // Lexical invariants of the emitted snippets: no mutable guest register
    // file, no host path, no includes, no RTTI/other std:: use (the base
    // pointer's std::uint8_t element type is the only allowed std:: token),
    // no global base, no time/random data.
    const std::string all = result.declaration + "\n" + result.definition;
    for (const char* forbidden :
         {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
          "std::string", "std::vector", "std::memcpy", "std::abort",
          "g_base", "set_base", "include", "#", "/Users", "/home", "C:\\",
          "time", "rand", "clock"}) {
        CHECK(all.find(forbidden) == std::string::npos);
    }
    // Base-first host ABI: the base pointer is the first host parameter and
    // the generated body never reads a global base.
    CHECK(all.find("(std::uint8_t* base") != std::string::npos);
    CHECK(all.find("g_base") == std::string::npos);
    CHECK(all.find("set_base") == std::string::npos);
    // Function body is straight-line SSA: every value is a `const u32 vN`
    // local assigned exactly once; there is no assignment to a register name.
    CHECK(result.definition.find("const u32 v0 = 0x00000007u;") !=
          std::string::npos);
    CHECK(result.definition.find("return v1;") != std::string::npos);

    // Determinism: same input -> byte-identical snippets.
    LeafCodegenResult second;
    Diagnostic diagnostic;
    const std::vector<u8> bytes{0xB8, 0x07, 0x00, 0x00, 0x00,
                                0x83, 0xC0, 0x08, 0xC3};
    CHECK(codegen::generate_leaf_function(
        entry, std::span<const u8>(bytes.data(), bytes.size()), kEa, &second,
        &diagnostic));
    CHECK(second.symbol == result.symbol);
    CHECK(second.declaration == result.declaration);
    CHECK(second.definition == result.definition);
}

void test_symbol_from_ea_only() {
    // The symbol is derived from the EA, independent of any export/name hint.
    const guest_ea ea = 0x00401ABC;
    abi::FunctionEntry entry = make_entry(ea, 6, leaf_abi());
    entry.module = 1;
    entry.export_name = "some_unrelated_export_name";
    // mov eax,1 ; ret
    const LeafCodegenResult result =
        expect_ok("symbol from EA", entry,
                  {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}, ea);
    CHECK(result.symbol == "age::engine::generated::lift_fn_1_00401abc");
    CHECK(result.declaration ==
          "u32 lift_fn_1_00401abc(std::uint8_t* base);");
    CHECK(result.definition.find(
              "u32 lift_fn_1_00401abc(std::uint8_t* base) {") !=
          std::string::npos);
    CHECK(result.definition.find("// guest fn 0x00401abc") !=
          std::string::npos);
    CHECK(result.definition.find("some_unrelated_export_name") ==
          std::string::npos);
}

void test_structural_skips() {
    // Standard frame prologue/epilogue plus sub esp are skipped; no guest
    // ESP/EBP state appears in the generated definition.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 15, leaf_abi());
        // push ebp; mov ebp,esp; sub esp,0x10; mov eax,7;
        // mov esp,ebp; pop ebp; ret
        const LeafCodegenResult result =
            expect_ok("standard prologue", entry,
                      {0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0xB8, 0x07,
                       0x00, 0x00, 0x00, 0x89, 0xEC, 0x5D, 0xC3},
                      kEa);
        const std::string expected =
            "// guest fn 0x00401000\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
            "    const u32 v0 = 0x00000007u;\n"
            "    return v0;\n"
            "}";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, leaf_abi());
        // push ebp; mov ebp,esp; mov eax,7; leave; ret
        const LeafCodegenResult result =
            expect_ok("leave epilogue", entry,
                      {0x55, 0x89, 0xE5, 0xB8, 0x07, 0x00, 0x00, 0x00,
                       0xC9, 0xC3},
                      kEa);
        CHECK(result.definition.find("const u32 v0 = 0x00000007u;") !=
              std::string::npos);
        CHECK(result.definition.find("return v0;") != std::string::npos);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 12, leaf_abi());
        // sub esp,0x100 (imm32); mov eax,7; ret
        const LeafCodegenResult result =
            expect_ok("sub esp imm32", entry,
                      {0x81, 0xEC, 0x00, 0x01, 0x00, 0x00, 0xB8, 0x07,
                       0x00, 0x00, 0x00, 0xC3},
                      kEa);
        CHECK(result.definition.find("const u32 v0 = 0x00000007u;") !=
              std::string::npos);
        // NOP is skipped and does not create an SSA value.
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, leaf_abi());
        // nop; mov eax,7; ret
        const LeafCodegenResult result =
            expect_ok("nop", entry,
                      {0x90, 0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3}, kEa);
        CHECK(result.definition.find("const u32 v0 = 0x00000007u;") !=
              std::string::npos);
        CHECK(result.definition.find("v1") == std::string::npos);
    }
}

void test_ecx_edx_allowed_and_ssa() {
    const abi::FunctionEntry entry = make_entry(kEa, 15, leaf_abi());
    // mov ecx,5 ; mov edx,3 ; mov eax,ecx ; add eax,edx ; ret
    const LeafCodegenResult result =
        expect_ok("ecx/edx writes", entry,
                  {0xB9, 0x05, 0x00, 0x00, 0x00, 0xBA, 0x03, 0x00,
                   0x00, 0x00, 0x89, 0xC8, 0x01, 0xD0, 0xC3},
                  kEa);
    const std::string expected =
        "// guest fn 0x00401000\n"
        "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
        "    const u32 v0 = 0x00000005u;\n"
        "    const u32 v1 = 0x00000003u;\n"
        "    const u32 v2 = v0;\n"
        "    const u32 v3 = (v2 + v1);\n"
        "    return v3;\n"
        "}";
    CHECK(result.definition == expected);
}

void test_all_arithmetic_ops() {
    const abi::FunctionEntry entry = make_entry(kEa, 18, leaf_abi());
    // mov eax,0x20; sub eax,1; and eax,0xF; or eax,1; xor eax,3; ret
    const LeafCodegenResult result =
        expect_ok("arithmetic ops", entry,
                  {0xB8, 0x20, 0x00, 0x00, 0x00, 0x83, 0xE8, 0x01,
                   0x83, 0xE0, 0x0F, 0x83, 0xC8, 0x01, 0x83, 0xF0,
                   0x03, 0xC3},
                  kEa);
    const std::string expected =
        "// guest fn 0x00401000\n"
        "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
        "    const u32 v0 = 0x00000020u;\n"
        "    const u32 v1 = (v0 - 0x00000001u);\n"
        "    const u32 v2 = (v1 & 0x0000000fu);\n"
        "    const u32 v3 = (v2 | 0x00000001u);\n"
        "    const u32 v4 = (v3 ^ 0x00000003u);\n"
        "    return v4;\n"
        "}";
    CHECK(result.definition == expected);
}


void test_immediate_sign_extension_and_wrap() {
    {
        const abi::FunctionEntry entry = make_entry(kEa, 9, leaf_abi());
        // mov eax,-1 ; add eax,1 ; ret (32-bit unsigned wraparound, no UB).
        const LeafCodegenResult result =
            expect_ok("mov eax,-1; add eax,1; ret", entry,
                      {0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0x83, 0xC0, 0x01, 0xC3},
                      kEa);
        const std::string expected =
            "// guest fn 0x00401000\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
            "    const u32 v0 = 0xffffffffu;\n"
            "    const u32 v1 = (v0 + 0x00000001u);\n"
            "    return v1;\n"
            "}";
        CHECK(result.definition == expected);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, leaf_abi());
        // mov eax,0 ; add eax,0xfffffff0 ; ret (imm32 as unsigned u32).
        const LeafCodegenResult result =
            expect_ok("add eax,0xfffffff0", entry,
                      {0xB8, 0x00, 0x00, 0x00, 0x00, 0x05, 0xF0, 0xFF,
                       0xFF, 0xFF, 0xC3},
                      kEa);
        const std::string expected =
            "// guest fn 0x00401000\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
            "    const u32 v0 = 0x00000000u;\n"
            "    const u32 v1 = (v0 + 0xfffffff0u);\n"
            "    return v1;\n"
            "}";
        CHECK(result.definition == expected);
    }
}


void test_zeroing_idioms() {
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // xor eax,eax ; ret: EAX is not defined at entry, but the zeroing
        // idiom reads neither operand and writes EAX to a zero SSA value.
        const LeafCodegenResult result =
            expect_ok("xor eax,eax; ret", entry, {0x31, 0xC0, 0xC3}, kEa);
        const std::string expected =
            "// guest fn 0x00401000\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
            "    const u32 v0 = 0u;\n"
            "    return v0;\n"
            "}";
        CHECK(result.definition == expected);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // sub eax,eax ; ret is the other zeroing idiom form.
        const LeafCodegenResult result =
            expect_ok("sub eax,eax; ret", entry, {0x29, 0xC0, 0xC3}, kEa);
        const std::string expected =
            "// guest fn 0x00401000\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
            "    const u32 v0 = 0u;\n"
            "    return v0;\n"
            "}";
        CHECK(result.definition == expected);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, leaf_abi());
        // mov ecx,1; xor ecx,ecx; mov eax,ecx; ret -> returns the zeroed ECX.
        const LeafCodegenResult result =
            expect_ok("xor ecx,ecx then mov eax,ecx", entry,
                      {0xB9, 0x01, 0x00, 0x00, 0x00, 0x31, 0xC9, 0x89,
                       0xC8, 0xC3},
                      kEa);
        const std::string expected =
            "// guest fn 0x00401000\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base) {\n"
            "    const u32 v0 = 0x00000001u;\n"
            "    const u32 v1 = 0u;\n"
            "    const u32 v2 = v1;\n"
            "    return v2;\n"
            "}";
        CHECK(result.definition == expected);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, leaf_abi());
        // mov eax,1; xor eax,ecx; ret: different registers are NOT a zeroing
        // idiom, so the undefined ECX read is still an error.
        expect_failure("xor eax,ecx is not a zeroing idiom", entry,
                       {0xB8, 0x01, 0x00, 0x00, 0x00, 0x31, 0xC8, 0xC3},
                       kEa, kCodeUndef, kEa + 5, "undefined GPR ECX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, leaf_abi());
        // mov eax,1; sub eax,ecx; ret: same RMW rule for SUB.
        expect_failure("sub eax,ecx is not a zeroing idiom", entry,
                       {0xB8, 0x01, 0x00, 0x00, 0x00, 0x29, 0xC8, 0xC3},
                       kEa, kCodeUndef, kEa + 5, "undefined GPR ECX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // xor edi,edi; ret: zeroing does not relax the V1 leaf write set.
        expect_failure("xor edi,edi write restriction", entry,
                       {0x31, 0xFF, 0xC3}, kEa, kCodeForm, kEa, "EDI");
    }
}

void test_ret_imm_cleanup_metadata() {
    {
        abi::GuestAbi abi = leaf_abi();
        abi.cleanup.ret_imm_bytes = 4;
        const abi::FunctionEntry entry = make_entry(kEa, 8, abi);
        // mov eax,1; ret 4
        const LeafCodegenResult result =
            expect_ok("ret imm matches ABI cleanup", entry,
                      {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC2, 0x04, 0x00},
                      kEa);
        CHECK(result.definition.find("return v0;") != std::string::npos);
    }
    {
        // ret 4 without matching ABI cleanup metadata.
        const abi::FunctionEntry entry = make_entry(kEa, 8, leaf_abi());
        const Diagnostic diag =
            expect_failure("ret imm mismatch", entry,
                           {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC2, 0x04, 0x00},
                           kEa, kCodeLayout, kEa + 5, "cleanup.ret_imm_bytes");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "ret");
    }
    {
        // Plain ret with non-zero ABI cleanup metadata.
        abi::GuestAbi abi = leaf_abi();
        abi.cleanup.ret_imm_bytes = 4;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        const Diagnostic diag =
            expect_failure("plain ret with cleanup metadata", entry,
                           {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}, kEa,
                           kCodeLayout, kEa + 5, "cleanup.ret_imm_bytes");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "ret");
    }
}

void test_abi_shape_rejections() {
    const std::initializer_list<u8> body = {0xB8, 0x07, 0x00, 0x00, 0x00,
                                            0xC3};
    {
        abi::GuestAbi abi = leaf_abi();
        abi.params_count = 1;
        abi::GuestParam param;
        param.index = 0;
        param.cls = abi::AbiClass::I32;
        param.size = 4;
        abi.params.push_back(param);
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI with params", entry, body, kEa, kCodeAbi,
                       std::nullopt, "zero-parameter");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.arg_area_mode = abi::ArgAreaMode::InMemory;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI InMemory arg area", entry, body, kEa, kCodeAbi,
                       std::nullopt, "ArgAreaMode::Direct");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.kind = abi::RetKind::Void;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI Void return", entry, body, kEa, kCodeAbi,
                       std::nullopt, "RetKind::I32");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.kind = abi::RetKind::I64;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI I64 return", entry, body, kEa, kCodeAbi,
                       std::nullopt, "RetKind::I32");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.value_cls = abi::AbiClass::I64;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI return value_cls", entry, body, kEa, kCodeAbi,
                       std::nullopt, "value_cls");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.regs = abi::RegSet::of(abi::Reg::EDX);
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI return EDX only", entry, body, kEa, kCodeAbi,
                       std::nullopt, "ReturnDesc.regs");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI return EAX+EDX", entry, body, kEa, kCodeAbi,
                       std::nullopt, "ReturnDesc.regs");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.regs = abi::RegSet{};
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI return empty regs", entry, body, kEa, kCodeAbi,
                       std::nullopt, "ReturnDesc.regs");
    }
    {
        abi::GuestAbi abi = leaf_abi();
        abi.ret.width_bits = 16;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("ABI 16-bit return width", entry, body, kEa, kCodeAbi,
                       std::nullopt, "width_bits");
    }
    {
        // A name hint never rescues an unsupported ABI shape.
        abi::GuestAbi abi = leaf_abi();
        abi.params_count = 1;
        abi.params.push_back(abi::GuestParam{});
        abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        entry.export_name = "wsprintfA";
        expect_failure("named function with params ABI", entry, body, kEa,
                       kCodeAbi, std::nullopt, "zero-parameter");
    }
}


void test_abi_identity_and_param_count_mismatch() {
    const std::initializer_list<u8> body = {0xB8, 0x07, 0x00, 0x00, 0x00,
                                            0xC3};
    {
        // Missing identity: abi_id is the unknown sentinel.
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.abi_id = abi::kUnknownAbi;
        expect_failure("ABI identity missing", entry, body, kEa, kCodeAbi,
                       std::nullopt, "abi_id");
    }
    {
        // Embedded GuestAbi.id does not match FunctionEntry.abi_id (the old
        // default id=0 shape).
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.abi.id = 0;
        expect_failure("ABI identity abi.id=0", entry, body, kEa, kCodeAbi,
                       std::nullopt, "abi.id");
    }
    {
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.abi_id = entry.abi.id + 1;
        expect_failure("ABI identity abi_id mismatch", entry, body, kEa,
                       kCodeAbi, std::nullopt, "abi.id");
    }
    {
        // params_count says 1 but no GuestParam is present.
        abi::GuestAbi abi = leaf_abi();
        abi.params_count = 1;
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("params_count 1 with empty params", entry, body, kEa,
                       kCodeAbi, std::nullopt, "zero-parameter");
    }
    {
        // params vector has an entry but params_count says 0.
        abi::GuestAbi abi = leaf_abi();
        abi.params_count = 0;
        abi.params.push_back(abi::GuestParam{});
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure("params present with params_count 0", entry, body, kEa,
                       kCodeAbi, std::nullopt, "zero-parameter");
    }
}

void test_range_and_code_base_rejections() {
    const std::initializer_list<u8> body = {0xB8, 0x07, 0x00, 0x00, 0x00,
                                            0xC3};
    {
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.ranges.push_back(entry.ranges[0]);
        expect_failure("two ranges", entry, body, kEa, kCodeLayout,
                       std::nullopt, "exactly one");
    }
    {
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.ranges.clear();
        expect_failure("no ranges", entry, body, kEa, kCodeLayout,
                       std::nullopt, "exactly one");
    }
    {
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.ranges[0].begin = kEa + 1;
        entry.ranges[0].end = kEa + 1 + 6;
        expect_failure("range begin mismatch", entry, body, kEa, kCodeLayout,
                       std::nullopt, "range.begin");
    }
    {
        // Entry says 5 bytes, caller supplies 6 bytes of code.
        abi::FunctionEntry entry = make_entry(kEa, 5, leaf_abi());
        expect_failure("range size mismatch", entry, body, kEa, kCodeLayout,
                       std::nullopt, "code.size");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        expect_failure("code base mismatch", entry, body, kEa + 1,
                       kCodeLayout, std::nullopt, "code_base");
    }
    {
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.ranges[0].begin = kEa;
        entry.ranges[0].end = kEa - 1;  // end < begin
        expect_failure("inverted range", entry, body, kEa, kCodeLayout,
                       std::nullopt, "range.end >= range.begin");
    }
    {
        // EA 0 is the reserved null guest_fn32 and is rejected even when the
        // range/code numbers are otherwise self-consistent.
        abi::FunctionEntry entry = make_entry(0, 6, leaf_abi());
        expect_failure("EA 0", entry, body, 0, kCodeLayout, std::nullopt,
                       "non-zero function EA");
    }
    {
        // RangeRole currently only defines NormalBody; a cast value must still
        // be rejected rather than silently accepted.
        abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        entry.ranges[0].role = static_cast<abi::RangeRole>(1);
        expect_failure("non-NormalBody range role", entry, body, kEa,
                       kCodeLayout, std::nullopt, "NormalBody");
    }
}

void test_branch_cmp_call_memory_and_wide_rejections() {
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        const Diagnostic diag =
            expect_failure("jmp rel8", entry, {0xEB, 0x00, 0xC3}, kEa,
                           kCodeForm, kEa, "outside the V1 leaf table");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "jmp");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        const Diagnostic diag =
            expect_failure("je rel8", entry, {0x74, 0x00, 0xC3}, kEa,
                           kCodeForm, kEa, "outside the V1 leaf table");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "jz");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        const Diagnostic diag =
            expect_failure("jmp rel32", entry,
                           {0xE9, 0x00, 0x00, 0x00, 0x00, 0xC3}, kEa,
                           kCodeForm, kEa, "outside the V1 leaf table");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "jmp");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        const Diagnostic diag =
            expect_failure("cmp eax,1", entry, {0x83, 0xF8, 0x01, 0xC3}, kEa,
                           kCodeForm, kEa, "outside the V1 leaf table");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "cmp");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        const Diagnostic diag =
            expect_failure("test eax,eax", entry, {0x85, 0xC0, 0xC3}, kEa,
                           kCodeForm, kEa, "outside the V1 leaf table");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "test");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        const Diagnostic diag =
            expect_failure("call rel32", entry,
                           {0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3}, kEa,
                           kCodeOpUnclassified, kEa);
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "call");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        const Diagnostic diag =
            expect_failure("call eax", entry, {0xFF, 0xD0, 0xC3}, kEa,
                           kCodeOpUnclassified, kEa);
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "call");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        expect_failure("mov eax,[ebx]", entry, {0x8B, 0x03, 0xC3}, kEa,
                       kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        expect_failure("add eax,[ebx]", entry, {0x03, 0x03, 0xC3}, kEa,
                       kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        // mov eax,[ebp+4] is an ESP/EBP use in S0a; V1 leaf reports the
        // stricter gen.form_unsupported.
        expect_failure("mov eax,[ebp+4]", entry, {0x8B, 0x45, 0x04, 0xC3},
                       kEa, kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        expect_failure("mov al,bl", entry, {0x88, 0xD8, 0xC3}, kEa,
                       kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        expect_failure("mov ax,cx", entry, {0x66, 0x89, 0xC8, 0xC3}, kEa,
                       kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        const Diagnostic diag =
            expect_failure("x87 fadd", entry, {0xD8, 0xC1, 0xC3}, kEa,
                           kCodeOpUnclassified, kEa);
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "fadd");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        const Diagnostic diag =
            expect_failure("x87 fldz", entry, {0xD9, 0xEE, 0xC3}, kEa,
                           kCodeOpUnclassified, kEa);
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "fldz");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        const Diagnostic diag =
            expect_failure("SSE xorps", entry, {0x0F, 0x57, 0xC0, 0xC3}, kEa,
                           kCodeOpUnclassified, kEa);
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "xorps");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        expect_failure("rep mov", entry, {0xF3, 0x89, 0xC8, 0xC3}, kEa,
                       kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 2, leaf_abi());
        expect_failure("rep ret", entry, {0xF3, 0xC3}, kEa, kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        expect_failure("lock add", entry, {0xF0, 0x01, 0x00, 0xC3}, kEa,
                       kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        expect_failure("fs segment override", entry, {0x64, 0x89, 0xC8, 0xC3},
                       kEa, kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 2, leaf_abi());
        expect_failure("push eax", entry, {0x50, 0xC3}, kEa, kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 2, leaf_abi());
        expect_failure("pop eax", entry, {0x58, 0xC3}, kEa, kCodeForm, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        expect_failure("multi-byte nop", entry, {0x0F, 0x1F, 0x00, 0xC3},
                       kEa, kCodeForm, kEa);
    }
}

void test_undefined_reads_and_write_restrictions() {
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov eax,ecx (ECX undefined at entry)
        const Diagnostic diag =
            expect_failure("read undefined ECX", entry, {0x89, 0xC8, 0xC3},
                           kEa, kCodeUndef, kEa, "undefined GPR ECX");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "mov");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        // add eax,1 with EAX undefined (destination is also a source)
        expect_failure("read undefined EAX", entry, {0x83, 0xC0, 0x01, 0xC3},
                       kEa, kCodeUndef, kEa, "undefined GPR EAX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov eax,esi (ESI undefined)
        expect_failure("read undefined ESI", entry, {0x89, 0xF0, 0xC3}, kEa,
                       kCodeUndef, kEa, "undefined GPR ESI");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov eax,edx (EDX undefined)
        expect_failure("read undefined EDX", entry, {0x89, 0xD0, 0xC3}, kEa,
                       kCodeUndef, kEa, "undefined GPR EDX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov eax,ebx (EBX undefined)
        expect_failure("read undefined EBX", entry, {0x89, 0xD8, 0xC3}, kEa,
                       kCodeUndef, kEa, "undefined GPR EBX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov eax,edi (Edi undefined)
        expect_failure("read undefined EDI", entry, {0x89, 0xF8, 0xC3}, kEa,
                       kCodeUndef, kEa, "undefined GPR EDI");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, leaf_abi());
        // mov eax,7 ; add eax,edx ; ret -> destination defined, source EDX not.
        expect_failure("read undefined EDX as add source", entry,
                       {0xB8, 0x07, 0x00, 0x00, 0x00, 0x01, 0xD0, 0xC3}, kEa,
                       kCodeUndef, kEa + 5, "undefined GPR EDX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, leaf_abi());
        // mov eax,7 ; mov ebx,eax ; ret -> EBX write is a leaf restriction.
        expect_failure("write EBX", entry,
                       {0xB8, 0x07, 0x00, 0x00, 0x00, 0x89, 0xC3, 0xC3}, kEa,
                       kCodeForm, kEa + 5, "EBX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        // mov esi,1 ; ret -> EBX/ESI/EDI are not writable.
        expect_failure("write ESI", entry,
                       {0xBE, 0x01, 0x00, 0x00, 0x00, 0xC3}, kEa, kCodeForm,
                       kEa, "ESI");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        // mov edi,1 ; ret
        expect_failure("write EDI", entry,
                       {0xBF, 0x01, 0x00, 0x00, 0x00, 0xC3}, kEa, kCodeForm,
                       kEa, "EDI");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        // add ebx,1 ; ret -> write restriction is reported before the
        // undefined-read check (EBX is also undefined at entry).
        expect_failure("write EBX via add", entry,
                       {0x83, 0xC3, 0x01, 0xC3}, kEa, kCodeForm, kEa, "EBX");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov eax,esp -> ESP/EBP value operation in the V1 leaf.
        expect_failure("mov eax,esp", entry, {0x89, 0xE0, 0xC3}, kEa,
                       kCodeForm, kEa, "ESP/EBP value");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // mov ebp,eax
        expect_failure("mov ebp,eax", entry, {0x89, 0xC5, 0xC3}, kEa,
                       kCodeForm, kEa, "ESP/EBP value");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // add eax,esp
        expect_failure("add eax,esp", entry, {0x01, 0xE0, 0xC3}, kEa,
                       kCodeForm, kEa, "ESP/EBP value");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, leaf_abi());
        // and esp,-16 -> unrecognized ESP use; V1 leaf form_unsupported.
        expect_failure("and esp,-16", entry, {0x83, 0xE4, 0xF0, 0xC3}, kEa,
                       kCodeForm, kEa, "ESP/EBP value");
    }
}

void test_missing_ret_trailing_and_empty() {
    {
        const abi::FunctionEntry entry = make_entry(kEa, 5, leaf_abi());
        // mov eax,7 but no ret.
        const Diagnostic diag =
            expect_failure("missing ret", entry,
                           {0xB8, 0x07, 0x00, 0x00, 0x00}, kEa, kCodeForm,
                           std::nullopt, "no ret");
        CHECK(!diag.insn_ea.has_value());
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 1, leaf_abi());
        // ret with EAX undefined.
        const Diagnostic diag =
            expect_failure("ret with undefined EAX", entry, {0xC3}, kEa,
                           kCodeUndef, kEa, "defined EAX SSA value");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "ret");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        // mov ecx,5 ; ret: ECX is defined but EAX is not.
        expect_failure("ret with only ECX defined", entry,
                       {0xB9, 0x05, 0x00, 0x00, 0x00, 0xC3}, kEa, kCodeUndef,
                       kEa + 5, "defined EAX SSA value");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, leaf_abi());
        // mov eax,7 ; ret ; nop -> trailing reachable byte.
        const Diagnostic diag =
            expect_failure("trailing byte after ret", entry,
                           {0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3, 0x90}, kEa,
                           kCodeForm, kEa + 5, "trailing byte");
        CHECK(diag.mnemonic.has_value() && diag.mnemonic.value() == "ret");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 0, leaf_abi());
        // Empty code range -> decode failure at the entry EA.
        const Diagnostic diag =
            expect_failure("empty code", entry, {}, kEa, kCodeDecode, kEa,
                           "no guest bytes");
        CHECK(!diag.mnemonic.has_value());
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 3, leaf_abi());
        // Truncated immediate: mov eax, imm32 with only 3 bytes.
        expect_failure("truncated instruction", entry,
                       {0xB8, 0x07, 0x00}, kEa, kCodeDecode, kEa);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
        // First instruction decodes, second is an incomplete prefix.
        const Diagnostic diag =
            expect_failure("decode error at second instruction", entry,
                           {0xB8, 0x07, 0x00, 0x00, 0x00, 0x0F}, kEa,
                           kCodeDecode, kEa + 5);
        CHECK(diag.fn_ea.has_value() && diag.fn_ea.value() == kEa);
    }
}

void test_null_arguments() {
    const abi::FunctionEntry entry = make_entry(kEa, 6, leaf_abi());
    const std::vector<u8> code{0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3};
    {
        Diagnostic diagnostic;
        const bool ok = codegen::generate_leaf_function(
            entry, std::span<const u8>(code.data(), code.size()), kEa, nullptr,
            &diagnostic);
        CHECK(!ok);
        CHECK(diagnostic.phase == "emit");
        CHECK(diagnostic.code == kCodeForm);
        CHECK(diagnostic.reason.find("output pointer") != std::string::npos);
    }
    {
        // A null diagnostic pointer still reports failure without crashing.
        LeafCodegenResult out = sentinel_result();
        const bool ok = codegen::generate_leaf_function(
            entry, std::span<const u8>(code.data(), code.size()), kEa, &out,
            nullptr);
        CHECK(ok);
    }
    {
        // Invalid ABI + null diagnostic pointer: false, no crash, no output.
        abi::GuestAbi abi = leaf_abi();
        abi.ret.kind = abi::RetKind::Void;
        const abi::FunctionEntry bad = make_entry(kEa, 6, abi);
        LeafCodegenResult out = sentinel_result();
        const bool ok = codegen::generate_leaf_function(
            bad, std::span<const u8>(code.data(), code.size()), kEa, &out,
            nullptr);
        CHECK(!ok);
        CHECK(out.symbol == "sentinel.symbol");
    }
}

bool call_generate_v2(const abi::FunctionEntry& entry,
                      std::initializer_list<u8> bytes, guest_ea code_base,
                      LeafCodegenResult* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_simple_frame_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2(const char* label,
                               const abi::FunctionEntry& entry,
                               std::initializer_list<u8> bytes,
                               guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 success, got code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.symbol != "sentinel.symbol");
    CHECK(out.declaration != "sentinel.declaration");
    CHECK(out.definition != "sentinel.definition");
    return out;
}

Diagnostic expect_failure_v2(const char* label,
                             const abi::FunctionEntry& entry,
                             std::initializer_list<u8> bytes,
                             guest_ea code_base, const char* expected_code,
                             std::optional<guest_ea> expected_insn_ea,
                             const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: expected V2 failure code=%s, but "
                             "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value()
                         ? diagnostic.form->c_str()
                         : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            if (diagnostic.insn_ea.value() != expected_insn_ea.value()) {
                std::fprintf(stderr,
                             "FAIL %s: expected V2 insn_ea=0x%x, got 0x%x "
                             "(form=%s reason=%s)\n",
                             label,
                             static_cast<unsigned>(expected_insn_ea.value()),
                             static_cast<unsigned>(diagnostic.insn_ea.value()),
                             diagnostic.form.has_value()
                                 ? diagnostic.form->c_str()
                                 : "(none)",
                             diagnostic.reason.c_str());
            }
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

bool call_generate_v2_memory(const abi::FunctionEntry& entry,
                             std::initializer_list<u8> bytes,
                             guest_ea code_base, LeafCodegenResult* out,
                             Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_memory_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_memory(const char* label,
                                      const abi::FunctionEntry& entry,
                                      std::initializer_list<u8> bytes,
                                      guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_memory(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.symbol != "sentinel.symbol");
    CHECK(out.declaration != "sentinel.declaration");
    CHECK(out.definition != "sentinel.definition");
    return out;
}

Diagnostic expect_failure_v2_memory(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_memory(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 memory code=%s, got code=%s "
                     "form=%s reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}


bool call_generate_v2_flag(const abi::FunctionEntry& entry,
                           std::initializer_list<u8> bytes,
                           guest_ea code_base, LeafCodegenResult* out,
                           Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_flag_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_flag(const char* label,
                                    const abi::FunctionEntry& entry,
                                    std::initializer_list<u8> bytes,
                                    guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_flag(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_flag(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_flag(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 flag code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            if (diagnostic.insn_ea.value() != expected_insn_ea.value()) {
                std::fprintf(stderr,
                             "FAIL %s: expected V2 flag insn_ea=0x%x, got "
                             "0x%x (form=%s reason=%s)\n",
                             label,
                             static_cast<unsigned>(expected_insn_ea.value()),
                             static_cast<unsigned>(diagnostic.insn_ea.value()),
                             diagnostic.form.has_value()
                                 ? diagnostic.form->c_str()
                                 : "(none)",
                             diagnostic.reason.c_str());
            }
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    } else {
        CHECK(!diagnostic.insn_ea.has_value());
    }
    return diagnostic;
}

void test_v2_flag_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x8B, 0x55,
        0x0C, 0x8B, 0x02, 0x8B, 0x09, 0x39, 0x08, 0x1B, 0xD2, 0xF7,
        0xDA, 0x8D, 0x44, 0x12, 0xFF, 0x5D, 0xC3};

    // Positive: the real target's 27-byte sequence. Base-first host signature,
    // CF materialized for the sbb consumer, no ZF materialization, no guest
    // stack, no global base, guest memory reads through rd32.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 27, v2_flag_abi());
        const LeafCodegenResult result =
            expect_ok_v2_flag("V2 flag target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1);");
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 flag straight-line leaf; two "
            "stack args; host params from stack args; CF materialized only for "
            "sbb; guest memory reads via age::engine::mem::rd32; lea is "
            "arithmetic; no guest stack/branches/CFG)\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1) {\n"
            "    bool f_cf = false;\n"
            "    const u32 v0 = a0;\n"
            "    const u32 v1 = age::engine::mem::rd32(base, v0);\n"
            "    const u32 v2 = a1;\n"
            "    const u32 v3 = age::engine::mem::rd32(base, v2);\n"
            "    const u32 v4 = age::engine::mem::rd32(base, v1);\n"
            "    const u32 v5 = age::engine::mem::rd32(base, v3);\n"
            "    f_cf = (v5 < v4);\n"
            "    const u32 v6 = (v2 - v2 - static_cast<u32>(f_cf));\n"
            "    const u32 v7 = (0u - v6);\n"
            "    const u32 v8 = (v7 + v7 + 0xffffffffu);\n"
            "    return v8;\n"
            "}";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
        CHECK(result.definition.find("age::engine::mem::rd32(base, ") !=
              std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto ") == std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_flag_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: a test defines CF/ZF but nothing consumes them (no sbb/jcc);
    // neither flag is materialized. This proves ZF is not emitted just because
    // it was written.
    {
        abi::GuestAbi abi = v2_flag_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 13, abi);
        const LeafCodegenResult result = expect_ok_v2_flag(
            "V2 flag unused ZF/CF", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x85, 0xC1,
             0x5D, 0xC3},
            kEa);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("test") == std::string::npos);
    }

    // Positive: sbb consumes CF and defines a new CF that the next sbb
    // consumes; the second sbb's flags are dead. This exercises the sbb CF
    // output formula and flag liveness across straight-line instructions.
    {
        abi::GuestAbi abi = v2_flag_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 17, abi);
        const LeafCodegenResult result = expect_ok_v2_flag(
            "V2 flag sbb CF chain", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x39, 0xC8,
             0x19, 0xC0, 0x19, 0xC0, 0x5D, 0xC3},
            kEa);
        CHECK(result.definition.find(
                  "    f_cf = ((v0 < v0) || (f_cf && (v0 == v0)));") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
    }

    // Positive: neg defines CF, consumed by the following sbb.
    {
        abi::GuestAbi abi = v2_flag_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 15, abi);
        const LeafCodegenResult result = expect_ok_v2_flag(
            "V2 flag neg CF consumed by sbb", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0xF7, 0xD8,
             0x19, 0xC1, 0x5D, 0xC3},
            kEa);
        CHECK(result.definition.find("    f_cf = (v0 != 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
    }

    // Negative: ABI writes must equal facts.exit_writes.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 27, v2_abi());
        expect_failure_v2_flag("V2 flag ABI writes mismatch", entry, target,
                               kEa, kCodeAbi, std::nullopt, "writes");
    }
    // Negative: only one stack argument is read.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_flag_abi());
        expect_failure_v2_flag(
            "V2 flag one stack arg", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xC8, 0x5D, 0xC3},
            kEa, kCodeForm, std::nullopt, "stack");
    }
    // Negative: sbb reads CF before any definition.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 13, v2_flag_abi());
        expect_failure_v2_flag(
            "V2 flag sbb without CF", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x19, 0xC0,
             0x5D, 0xC3},
            kEa, kCodeUndef, kEa + 9, "CF/ZF");
    }
    // Negative: memory write and branch are outside the flag scope.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 13, v2_flag_abi());
        expect_failure_v2_flag(
            "V2 flag memory write", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x89, 0x08,
             0x5D, 0xC3},
            kEa, kCodeForm, kEa + 9, "memory writes");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 13, v2_flag_abi());
        expect_failure_v2_flag(
            "V2 flag branch", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0xEB, 0x00,
             0x5D, 0xC3},
            kEa, kCodeForm, kEa + 9, "branches");
    }
    // Negative: missing ret.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 9, v2_flag_abi());
        expect_failure_v2_flag(
            "V2 flag missing ret", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C},
            kEa, kCodeForm, std::nullopt, "no ret");
    }
}


bool call_generate_v2_i64(const abi::FunctionEntry& entry,
                          std::initializer_list<u8> bytes,
                          guest_ea code_base, LeafCodegenResult* out,
                          Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_i64_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_i64(const char* label,
                                   const abi::FunctionEntry& entry,
                                   std::initializer_list<u8> bytes,
                                   guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_i64(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_i64(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_i64(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 I64 code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_i64_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
        0x0F, 0xB6, 0x41, 0x0D, 0x99, 0x0F, 0xA4, 0xC2,
        0x08, 0x56, 0xC1, 0xE0, 0x08, 0x8B, 0xF0, 0x0F,
        0xB6, 0x41, 0x0C, 0x57, 0x8B, 0xFA, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x0B, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x0A, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x09, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x08, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x07, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0x99, 0xC1, 0xE6, 0x08, 0x0B,
        0xF0, 0x0F, 0xB6, 0x41, 0x06, 0x0B, 0xFA, 0x0F,
        0xA4, 0xF7, 0x08, 0xC1, 0xE6, 0x08, 0x99, 0x0B,
        0xC6, 0x0B, 0xD7, 0x5F, 0x5E, 0x5D, 0xC3,
    };

    // Positive: the real target's 135-byte sequence. Base-first u64-returning
    // signature, EDX:EAX assembled from u32 guest-register locals, cdq sign
    // extension, shld/shl/or, ESI/EDI local save/restore, helper rd32/rd8.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 135, v2_i64_abi());
        const LeafCodegenResult result =
            expect_ok_v2_i64("V2 I64 target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u64 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        const std::string expected = R"DEF(// guest fn 0x00401000 (probe-only V2 I64 straight-line leaf; one stack arg; base-first host ABI; guest EDX:EAX returned as host u64; cdq/shl/shld/or; ESI/EDI save/restore; guest memory reads via age::engine::mem::rd32/rd8; no guest stack; no branches/CFG)
// Guest ESI/EDI have no host register state: they are function-local u32s; push saves and pop restores the local, preserving the guest save/restore without a guest stack. Both halves of EDX:EAX are combined into the u64 return.
u64 lift_fn_3_00401000(std::uint8_t* base, u32 a0) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    u32 saved_esi = 0u;
    u32 saved_edi = 0u;
    r_eax = a0;
    r_ecx = age::engine::mem::rd32(base, r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x0000000du)));
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_edx = ((r_edx << 8) | (r_eax >> 24));
    saved_esi = r_esi;
    r_eax = (r_eax << 8);
    r_esi = r_eax;
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x0000000cu)));
    saved_edi = r_edi;
    r_edi = r_edx;
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_esi = (r_esi | r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x0000000bu)));
    r_edi = (r_edi | r_edx);
    r_edi = ((r_edi << 8) | (r_esi >> 24));
    r_esi = (r_esi << 8);
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_esi = (r_esi | r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x0000000au)));
    r_edi = (r_edi | r_edx);
    r_edi = ((r_edi << 8) | (r_esi >> 24));
    r_esi = (r_esi << 8);
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_esi = (r_esi | r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x00000009u)));
    r_edi = (r_edi | r_edx);
    r_edi = ((r_edi << 8) | (r_esi >> 24));
    r_esi = (r_esi << 8);
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_esi = (r_esi | r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x00000008u)));
    r_edi = (r_edi | r_edx);
    r_edi = ((r_edi << 8) | (r_esi >> 24));
    r_esi = (r_esi << 8);
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_esi = (r_esi | r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x00000007u)));
    r_edi = (r_edi | r_edx);
    r_edi = ((r_edi << 8) | (r_esi >> 24));
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_esi = (r_esi << 8);
    r_esi = (r_esi | r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x00000006u)));
    r_edi = (r_edi | r_edx);
    r_edi = ((r_edi << 8) | (r_esi >> 24));
    r_esi = (r_esi << 8);
    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);
    r_eax = (r_eax | r_esi);
    r_edx = (r_edx | r_edi);
    r_edi = saved_edi;
    r_esi = saved_esi;
    return (static_cast<u64>(r_edx) << 32) | static_cast<u64>(r_eax);
})DEF";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto ") == std::string::npos);
        CHECK(result.definition.find(
                  "age::engine::mem::rd32(base, r_eax)") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "static_cast<u32>(age::engine::mem::rd8(base, ") !=
              std::string::npos);
        CHECK(result.definition.find("? 0xffffffffu : 0u") !=
              std::string::npos);
        CHECK(result.definition.find("(r_edx << 8) | (r_eax >> 24)") !=
              std::string::npos);
        CHECK(result.definition.find("saved_esi") != std::string::npos);
        CHECK(result.definition.find("saved_edi") != std::string::npos);
        CHECK(result.definition.find(
                  "return (static_cast<u64>(r_edx) << 32) | "
                  "static_cast<u64>(r_eax);") != std::string::npos);

        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_i64_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: cdq sign-extends an arbitrary EAX (high bit set or clear)
    // into the EDX return half.
    {
        abi::GuestAbi abi = v2_i64_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        const abi::FunctionEntry entry = make_entry(kEa, 9, abi);
        const LeafCodegenResult result = expect_ok_v2_i64(
            "V2 I64 cdq sign extension", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x99, 0x5D, 0xC3}, kEa);
        CHECK(result.declaration ==
              "u64 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        CHECK(result.definition.find(
                  "    r_eax = a0;\n"
                  "    r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);\n"
                  "    return (static_cast<u64>(r_edx) << 32) | "
                  "static_cast<u64>(r_eax);\n") != std::string::npos);
        CHECK(result.definition.find("saved_esi") == std::string::npos);
        CHECK(result.definition.find("saved_edi") == std::string::npos);
    }

    // Negative: ABI writes must equal facts.exit_writes.
    {
        abi::GuestAbi abi = v2_i64_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 135, abi);
        expect_failure_v2_i64("V2 I64 ABI writes mismatch", entry, target, kEa,
                              kCodeAbi, std::nullopt, "writes");
    }
    // Negative: the V2 I64 codegen only accepts the I64/{EAX,EDX} ABI; an
    // I32/EAX ABI is rejected.
    {
        abi::GuestAbi abi = v2_i64_abi();
        abi.ret.kind = abi::RetKind::I32;
        abi.ret.value_cls = abi::AbiClass::I32;
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
        abi.ret.width_bits = 32;
        const abi::FunctionEntry entry = make_entry(kEa, 135, abi);
        expect_failure_v2_i64("V2 I64 rejects I32 return ABI", entry, target,
                              kEa, kCodeAbi, std::nullopt, "RetKind::I64");
    }
    // Negative: old V2 flag codegen keeps rejecting an I64/EDX:EAX ABI.
    {
        abi::GuestAbi abi = v2_flag_abi();
        abi.ret.kind = abi::RetKind::I64;
        abi.ret.value_cls = abi::AbiClass::I64;
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        abi.ret.width_bits = 64;
        const abi::FunctionEntry entry = make_entry(kEa, 135, abi);
        expect_failure_v2_flag("V2 flag rejects I64 ABI", entry, target, kEa,
                               kCodeAbi, std::nullopt, "RetKind::I32");
    }
    // Negative: a GPR read before write (facts entry_live_in) is loud.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_i64_abi());
        expect_failure_v2_i64(
            "V2 I64 entry live-in", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0xC8, 0x8B, 0x45, 0x08, 0x99, 0x5D,
             0xC3},
            kEa, kCodeUndef, std::nullopt, "read before write");
    }
    // Negative: memory write, branch, and missing ret remain loud.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 15, v2_i64_abi());
        expect_failure_v2_i64(
            "V2 I64 memory write", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08, 0xBA, 0x00, 0x00,
             0x00, 0x00, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6, "memory writes");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 15, v2_i64_abi());
        expect_failure_v2_i64(
            "V2 I64 branch", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0xBA, 0x00, 0x00,
             0x00, 0x00, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6, "branches");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_i64_abi());
        expect_failure_v2_i64(
            "V2 I64 missing ret", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x99, 0x5D}, kEa, kCodeForm,
            std::nullopt, "no ret");
    }
}



bool call_generate_v2_shift(const abi::FunctionEntry& entry,
                            std::initializer_list<u8> bytes,
                            guest_ea code_base, LeafCodegenResult* out,
                            Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_shift_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_shift(const char* label,
                                     const abi::FunctionEntry& entry,
                                     std::initializer_list<u8> bytes,
                                     guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_shift(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_shift(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_shift(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 shift code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_shift_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08,
        0x0F, 0xB6, 0x41, 0x11, 0x0F, 0xB6, 0x51, 0x10,
        0xC1, 0xE0, 0x08, 0x0B, 0xC2, 0x0F, 0xB6, 0x51,
        0x0F, 0x0F, 0xB6, 0x49, 0x0E, 0xC1, 0xE0, 0x08,
        0x0B, 0xC2, 0xC1, 0xE0, 0x08, 0x0B, 0xC1, 0x5D,
        0xC3,
    };

    // Positive: the real target's 41-byte sequence. Base-first u32-returning
    // signature, EAX returned directly, shl/or, movzx byte reads via rd8,
    // pointer read via rd32, no flags materialized, no guest stack.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 41, v2_shift_abi());
        const LeafCodegenResult result =
            expect_ok_v2_shift("V2 shift target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        const std::string expected = R"DEF(// guest fn 0x00401000 (probe-only V2 memory+shift straight-line leaf; one stack arg; base-first host ABI; mov/movzx/shl r32,imm8/or; guest memory reads via age::engine::mem::rd32/rd8; no guest stack; flags facts only/not materialized; no branches/CFG)
// Guest GPRs have no host register state: EAX/ECX/EDX are function-local u32s. shl is a 32-bit wrapping shift with the imm8 count masked by 0x1F (masked count 0 emits no assignment); or is 32-bit wrapping. The return is the EAX u32.
u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    r_eax = a0;
    r_ecx = age::engine::mem::rd32(base, r_eax);
    r_eax = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x00000011u)));
    r_edx = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x00000010u)));
    r_eax = (r_eax << 8);
    r_eax = (r_eax | r_edx);
    r_edx = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x0000000fu)));
    r_ecx = static_cast<u32>(age::engine::mem::rd8(base, (r_ecx + 0x0000000eu)));
    r_eax = (r_eax << 8);
    r_eax = (r_eax | r_edx);
    r_eax = (r_eax << 8);
    r_eax = (r_eax | r_ecx);
    return r_eax;
})DEF";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto ") == std::string::npos);
        CHECK(result.definition.find(
                  "age::engine::mem::rd32(base, r_eax)") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "static_cast<u32>(age::engine::mem::rd8(base, ") !=
              std::string::npos);
        CHECK(result.definition.find("(r_eax << 8)") != std::string::npos);
        CHECK(result.definition.find("(r_eax | r_edx)") != std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);

        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_shift_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: the imm8 count is masked with 0x1F (0x21 -> 1), and a masked
    // count of 0 emits no assignment (destination unchanged, no flags).
    {
        abi::GuestAbi abi = v2_shift_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 11, abi);
        const LeafCodegenResult result = expect_ok_v2_shift(
            "V2 shift count mask", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC1, 0xE0, 0x21, 0x5D,
             0xC3},
            kEa);
        CHECK(result.definition.find("r_eax = (r_eax << 1);") !=
              std::string::npos);
        CHECK(result.definition.find("<< 33") == std::string::npos);
    }
    {
        abi::GuestAbi abi = v2_shift_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 11, abi);
        const LeafCodegenResult result = expect_ok_v2_shift(
            "V2 shift zero masked count", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC1, 0xE0, 0x20, 0x5D,
             0xC3},
            kEa);
        CHECK(result.definition.find("<< ") == std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);
    }

    // Negative: ABI writes must equal facts.exit_writes.
    {
        abi::GuestAbi abi = v2_shift_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 41, abi);
        expect_failure_v2_shift("V2 shift ABI writes mismatch", entry, target,
                                kEa, kCodeAbi, std::nullopt, "writes");
    }
    // Negative: the V2 shift codegen only accepts the I32/EAX ABI; an I64
    // EDX:EAX ABI is rejected.
    {
        abi::GuestAbi abi = v2_shift_abi();
        abi.ret.kind = abi::RetKind::I64;
        abi.ret.value_cls = abi::AbiClass::I64;
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        abi.ret.width_bits = 64;
        const abi::FunctionEntry entry = make_entry(kEa, 41, abi);
        expect_failure_v2_shift("V2 shift rejects I64 return ABI", entry,
                                target, kEa, kCodeAbi, std::nullopt,
                                "RetKind::I32");
    }
    // Negative: an old scope (V2 memory) keeps rejecting the new shl op.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 41, v2_memory_one_abi());
        expect_failure_v2_memory("V2 memory rejects shift target", entry,
                                 target, kEa, kCodeOpUnclassified, kEa + 16);
    }
    // Negative: a GPR read before write (facts entry_live_in) is loud.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_shift_abi());
        expect_failure_v2_shift(
            "V2 shift entry live-in", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0xC8, 0x8B, 0x45, 0x08, 0x5D, 0xC3},
            kEa, kCodeUndef, std::nullopt, "read before write");
    }
    // Negative: memory write, div, branch and missing ret remain loud.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_shift_abi());
        expect_failure_v2_shift(
            "V2 shift memory write", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6, "memory writes");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_shift_abi());
        expect_failure_v2_shift(
            "V2 shift div", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xF7, 0xF1, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_shift_abi());
        expect_failure_v2_shift(
            "V2 shift branch", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6, "branches");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_shift_abi());
        expect_failure_v2_shift(
            "V2 shift missing ret", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D}, kEa, kCodeForm,
            std::nullopt, "no ret");
    }
}

bool call_generate_v2_fp(const abi::FunctionEntry& entry,
                         std::initializer_list<u8> bytes, guest_ea code_base,
                         LeafCodegenResult* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_fp_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_fp(const char* label,
                                  const abi::FunctionEntry& entry,
                                  std::initializer_list<u8> bytes,
                                  guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_fp(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_fp(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_fp(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP failure code=%s, but generation "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 FP code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_fp_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x25, 0x00,
        0x00, 0x80, 0xBF, 0x0D, 0x00, 0x00, 0x80, 0x3F,
        0x89, 0x45, 0x08, 0xD9, 0x45, 0x08, 0x5D, 0xC3,
    };

    // Positive: the real 24-byte target. Base-first host double signature,
    // [ebp+8] local arg slot, real and/or mask, fld dword -> host double,
    // guest ST0 return mapped to host double, no guest stack/memory/flags.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 24, v2_fp_abi());
        const LeafCodegenResult result =
            expect_ok_v2_fp("V2 FP target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "double lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        const std::string expected = R"DEF(// guest fn 0x00401000 (probe-only V2 FP straight-line leaf; one stack arg; base-first host ABI; mov/and/or 32-bit; [ebp+8] arg-slot write modeled as a local; fld dword -> host double; guest ST0 return mapped to host double; no guest stack; no fenv/MXCSR/x87 stack; flags facts only/not materialized; no branches/CFG)
// Guest GPRs have no host register state: EAX/ECX/EDX are function-local u32s. The guest [ebp+8] slot is a local u32 initialized from a0; mov [ebp+8],r32 updates it (not guest memory). fld dword [ebp+8] bit-casts the 32-bit pattern to host float and widens it to double (exact for finite/inf/zero; NaN payload is host-defined and not claimed); no fenv/MXCSR/x87 stack is modeled. The return is the ST0 double. The module-12 wrapper supplies <bit> for std::bit_cast.
double lift_fn_3_00401000(std::uint8_t* base, u32 a0) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 arg_slot_0 = a0;
    double st0 = 0.0;
    r_eax = arg_slot_0;
    r_eax = (r_eax & 0xbf800000u);
    r_eax = (r_eax | 0x3f800000u);
    arg_slot_0 = r_eax;
    st0 = static_cast<double>(std::bit_cast<float>(arg_slot_0));
    return st0;
})DEF";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("r_ebp") == std::string::npos);
        CHECK(result.definition.find("r_esp") == std::string::npos);
        CHECK(result.definition.find("push ") == std::string::npos);
        CHECK(result.definition.find("pop ") == std::string::npos);
        CHECK(result.definition.find("age::engine::mem::rd") ==
              std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto ") == std::string::npos);
        CHECK(result.definition.find("arg_slot_0 = r_eax;") !=
              std::string::npos);
        CHECK(result.definition.find("(r_eax & 0xbf800000u)") !=
              std::string::npos);
        CHECK(result.definition.find("(r_eax | 0x3f800000u)") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "st0 = static_cast<double>(std::bit_cast<float>(arg_slot_0));") !=
              std::string::npos);
        CHECK(result.definition.find("return st0;") != std::string::npos);

        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_fp_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: flags_written from and/or do not enter the ABI or generated
    // value flow; an ABI that records only the ST0 return write (no EAX write)
    // is also accepted because the return marker is ST0.
    {
        abi::GuestAbi abi = v2_fp_abi();
        abi.writes = abi::RegSet::of(abi::Reg::ST0);
        const abi::FunctionEntry entry = make_entry(kEa, 8, abi);
        const LeafCodegenResult result = expect_ok_v2_fp(
            "V2 FP return-only ST0 write", entry,
            {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0x5D, 0xC3}, kEa);
        CHECK(result.definition.find("return st0;") != std::string::npos);
    }

    // Negative: ABI writes must equal facts.exit_writes (EAX+ST0).
    {
        abi::GuestAbi abi = v2_fp_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 24, abi);
        expect_failure_v2_fp("V2 FP ABI writes mismatch", entry, target, kEa,
                             kCodeAbi, std::nullopt, "writes");
    }
    // Negative: the V2 FP codegen only accepts the F64/ST0 ABI.
    {
        abi::GuestAbi abi = v2_fp_abi();
        abi.ret.kind = abi::RetKind::I32;
        abi.ret.value_cls = abi::AbiClass::I32;
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
        abi.ret.width_bits = 32;
        const abi::FunctionEntry entry = make_entry(kEa, 24, abi);
        expect_failure_v2_fp("V2 FP rejects I32 return ABI", entry, target, kEa,
                             kCodeAbi, std::nullopt, "RetKind::F64");
    }
    {
        abi::GuestAbi abi = v2_fp_abi();
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 24, abi);
        expect_failure_v2_fp("V2 FP rejects EAX return location", entry, target,
                             kEa, kCodeAbi, std::nullopt, "ST0");
    }
    // Negative: GPR read before write is loud (facts entry_live_in).
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_fp_abi());
        expect_failure_v2_fp(
            "V2 FP entry live-in", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0xC3, 0xD9, 0x45, 0x08, 0x5D, 0xC3},
            kEa, kCodeUndef, std::nullopt, "read before write");
    }
    // Negative: memory write outside the arg slot, branch, call, fenv,
    // x87 arithmetic, FPU stack and non-dword fld are all rejected.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_fp_abi());
        expect_failure_v2_fp(
            "V2 FP memory write", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x08, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6, "memory writes");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_fp_abi());
        expect_failure_v2_fp("V2 FP branch", entry,
                             {0x55, 0x8B, 0xEC, 0xEB, 0x00, 0x5D, 0xC3}, kEa,
                             kCodeForm, kEa + 3, "branches");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_fp_abi());
        expect_failure_v2_fp(
            "V2 FP call", entry,
            {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3}, kEa,
            kCodeOpUnclassified, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_fp_abi());
        expect_failure_v2_fp("V2 FP fldcw fenv", entry,
                             {0x55, 0x8B, 0xEC, 0xD9, 0x28, 0x5D, 0xC3}, kEa,
                             kCodeOpUnclassified, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_fp_abi());
        expect_failure_v2_fp("V2 FP x87 fadd", entry,
                             {0x55, 0x8B, 0xEC, 0xD8, 0x00, 0x5D, 0xC3}, kEa,
                             kCodeOpUnclassified, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_fp_abi());
        expect_failure_v2_fp("V2 FP fld qword", entry,
                             {0x55, 0x8B, 0xEC, 0xDD, 0x00, 0x5D, 0xC3}, kEa,
                             kCodeForm, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_fp_abi());
        expect_failure_v2_fp("V2 FP fld st(1)", entry,
                             {0x55, 0x8B, 0xEC, 0xD9, 0xC1, 0x5D, 0xC3}, kEa,
                             kCodeForm, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_fp_abi());
        expect_failure_v2_fp("V2 FP fld local", entry,
                             {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0xFC, 0x5D, 0xC3},
                             kEa, kCodeEsp, kEa + 3);
    }
    // Negative: missing ret and a ret with no fld remain loud.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 6, v2_fp_abi());
        expect_failure_v2_fp("V2 FP missing ret", entry,
                             {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08}, kEa,
                             kCodeForm, std::nullopt, "no ret");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 13, v2_fp_abi());
        expect_failure_v2_fp(
            "V2 FP ret without fld", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x25, 0x00, 0x00, 0x80,
             0xBF, 0x5D, 0xC3},
            kEa, kCodeUndef, std::nullopt, "ST0");
    }
}

bool call_generate_v2_write(const abi::FunctionEntry& entry,
                            std::initializer_list<u8> bytes,
                            guest_ea code_base, LeafCodegenResult* out,
                            Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_write_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_write(const char* label,
                                     const abi::FunctionEntry& entry,
                                     std::initializer_list<u8> bytes,
                                     guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_write(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_write(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_write(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_write_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0,
        0x89, 0x01, 0x89, 0x41, 0x04, 0x89, 0x41, 0x08,
        0x89, 0x41, 0x0C, 0x5D, 0xC3,
    };

    // Positive: the real target's 21-byte sequence. Base-first mutable
    // signature, EAX/ECX locals, xor zeroing, four wr32 stores, no guest stack,
    // no flags local, no branches, one return.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 21, v2_write_abi());
        const LeafCodegenResult result =
            expect_ok_v2_write("V2 write target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 write/zeroing straight-line "
            "leaf; one stack arg; base-first host ABI; mov/xor r,r zeroing; "
            "guest memory stores via age::engine::mem::wr32; no guest stack; "
            "flags facts only/not materialized; no branches/CFG)\n"
            "// Guest GPRs have no host register state: EAX/ECX/EDX are "
            "function-local u32s. The zeroing idiom xor r,r emits an "
            "assignment of 0u (it reads neither operand). Each "
            "mov [base+disp],r32 becomes an unchecked "
            "age::engine::mem::wr32(base, ea, value) store with the 32-bit "
            "wrapping EA (base_gpr + disp); no host pointer enters the guest "
            "value domain. The return is the EAX u32. The module-12 wrapper "
            "supplies core/mem_helper.h.\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0) {\n"
            "    u32 r_eax = 0u;\n"
            "    u32 r_ecx = 0u;\n"
            "    u32 r_edx = 0u;\n"
            "    r_ecx = a0;\n"
            "    r_eax = 0u;\n"
            "    age::engine::mem::wr32(base, r_ecx, r_eax);\n"
            "    age::engine::mem::wr32(base, (r_ecx + 0x00000004u), "
            "r_eax);\n"
            "    age::engine::mem::wr32(base, (r_ecx + 0x00000008u), "
            "r_eax);\n"
            "    age::engine::mem::wr32(base, (r_ecx + 0x0000000cu), "
            "r_eax);\n"
            "    return r_eax;\n"
            "}";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("std::uint8_t* base") !=
              std::string::npos);
        CHECK(result.definition.find("const std::uint8_t*") ==
              std::string::npos);
        CHECK(result.definition.find("age::engine::mem::wr32") !=
              std::string::npos);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto") == std::string::npos);
        const std::size_t return_pos = result.definition.find("return r_eax;");
        CHECK(return_pos != std::string::npos);
        CHECK(result.definition.find("return r_eax;", return_pos + 1) ==
              std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_write_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: mov r32,imm32 and a negative displacement store; the EA is
    // computed with u32 wrapping.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 16, v2_write_abi());
        const LeafCodegenResult result = expect_ok_v2_write(
            "V2 write imm and negative disp", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xB8, 0x05, 0x00, 0x00,
             0x00, 0x89, 0x41, 0xFC, 0x5D, 0xC3},
            kEa);
        CHECK(result.definition.find("r_eax = 0x00000005u;") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "age::engine::mem::wr32(base, (r_ecx + 0xfffffffcu), r_eax);") !=
              std::string::npos);
    }

    // Negative: ABI writes must equal facts.exit_writes (EAX+ECX).
    {
        abi::GuestAbi abi = v2_write_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX)
                         .with(abi::Reg::ECX)
                         .with(abi::Reg::EDX);
        const abi::FunctionEntry entry = make_entry(kEa, 21, abi);
        expect_failure_v2_write("V2 write ABI writes mismatch", entry, target,
                                kEa, kCodeAbi, std::nullopt, "writes");
    }
    // Negative: the V2 write codegen only accepts the 1xI32/I32 ABI.
    {
        abi::GuestAbi abi = v2_write_abi();
        abi.ret.kind = abi::RetKind::F64;
        abi.ret.value_cls = abi::AbiClass::F64;
        abi.ret.regs = abi::RegSet::of(abi::Reg::ST0);
        abi.ret.width_bits = 64;
        const abi::FunctionEntry entry = make_entry(kEa, 21, abi);
        expect_failure_v2_write("V2 write rejects F64 return ABI", entry,
                                target, kEa, kCodeAbi, std::nullopt,
                                "RetKind::I32");
    }
    {
        abi::GuestAbi abi = v2_write_abi();
        abi.params.resize(2);
        abi.params[0].index = 0;
        abi.params[1] = abi.params[0];
        abi.params[1].index = 1;
        abi.params[1].loc.stack_off = 4;
        abi.params_count = 2;
        const abi::FunctionEntry entry = make_entry(kEa, 21, abi);
        expect_failure_v2_write("V2 write rejects two stack params", entry,
                                target, kEa, kCodeAbi, std::nullopt,
                                "exactly one");
    }
    // Negative: GPR read before write (facts entry_live_in) is loud.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 12, v2_write_abi());
        expect_failure_v2_write(
            "V2 write entry live-in", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x89, 0x01, 0x33, 0xC0,
             0x5D, 0xC3},
            kEa, kCodeUndef, std::nullopt, "read before write");
    }
    // Negative: general read, branch, call, local/arg-slot stores, EBX write,
    // non-zeroing xor, missing ret.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_write_abi());
        expect_failure_v2_write(
            "V2 write general memory read", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0x01, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_write_abi());
        expect_failure_v2_write(
            "V2 write branch", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xEB, 0x00, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6, "branches");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 13, v2_write_abi());
        expect_failure_v2_write(
            "V2 write call", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xE8, 0x00, 0x00, 0x00,
             0x00, 0x5D, 0xC3},
            kEa, kCodeOpUnclassified, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_write_abi());
        expect_failure_v2_write(
            "V2 write arg slot store", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x89, 0x45, 0x08, 0x5D,
             0xC3},
            kEa, kCodeEsp, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_write_abi());
        expect_failure_v2_write(
            "V2 write EBX destination", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0xD8, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_write_abi());
        expect_failure_v2_write(
            "V2 write non-zeroing xor", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC1, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_write_abi());
        expect_failure_v2_write(
            "V2 write missing ret", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x01,
             0x5D},
            kEa, kCodeForm, std::nullopt, "no ret");
    }
}

bool call_generate_v2_write_read(const abi::FunctionEntry& entry,
                                 std::initializer_list<u8> bytes,
                                 guest_ea code_base, LeafCodegenResult* out,
                                 Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_write_read_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_write_read(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_write_read(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read success, got code=%s "
                     "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_write_read(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_write_read(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 write-read code=%s, got code=%s "
                     "form=%s reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_write_read_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48,
        0x0C, 0x8B, 0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0,
        0x5D, 0xC2, 0x08, 0x00,
    };

    // Positive: real 20-byte stdcall copy target. Base-first mutable
    // signature with two host guest arguments, rd32 from a0+0Ch, wr32 to a1,
    // xor zeroing, one return. No guest stack/cleanup emission, no flags
    // local, no branches.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 20, v2_write_read_abi());
        const LeafCodegenResult result = expect_ok_v2_write_read(
            "V2 write-read target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1);");
        CHECK(result.definition.find(
                  "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 "
                  "a1) {") != std::string::npos);
        CHECK(result.definition.find("    r_eax = a0;\n") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "    r_ecx = age::engine::mem::rd32(base, (r_eax + "
                  "0x0000000cu));\n") != std::string::npos);
        CHECK(result.definition.find("    r_edx = a1;\n") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "    age::engine::mem::wr32(base, r_edx, r_ecx);\n") !=
              std::string::npos);
        CHECK(result.definition.find("    r_eax = 0u;\n") !=
              std::string::npos);
        CHECK(result.definition.find("std::uint8_t* base") !=
              std::string::npos);
        CHECK(result.definition.find("const std::uint8_t*") ==
              std::string::npos);
        CHECK(result.definition.find("age::engine::mem::rd32") !=
              std::string::npos);
        CHECK(result.definition.find("age::engine::mem::wr32") !=
              std::string::npos);
        CHECK(result.definition.find("stdcall") != std::string::npos);
        CHECK(result.definition.find("Callee cleanup") != std::string::npos);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto") == std::string::npos);
        const std::size_t return_pos = result.definition.find("return r_eax;");
        CHECK(return_pos != std::string::npos);
        CHECK(result.definition.find("return r_eax;", return_pos + 1) ==
              std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_write_read_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Negative: ABI writes must equal facts.exit_writes.
    {
        abi::GuestAbi abi = v2_write_read_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 20, abi);
        expect_failure_v2_write_read("V2 write-read ABI writes mismatch",
                                     entry, target, kEa, kCodeAbi,
                                     std::nullopt, "writes");
    }
    // Negative: cleanup must be Callee with ret_imm 8.
    {
        abi::GuestAbi abi = v2_write_read_abi();
        abi.cleanup.owner = abi::CleanupOwner::Caller;
        abi.cleanup.ret_imm_bytes = 0;
        const abi::FunctionEntry entry = make_entry(kEa, 20, abi);
        expect_failure_v2_write_read("V2 write-read rejects Caller cleanup",
                                     entry, target, kEa, kCodeAbi,
                                     std::nullopt, "Callee cleanup");
    }
    {
        abi::GuestAbi abi = v2_write_read_abi();
        abi.cleanup.ret_imm_bytes = 4;
        const abi::FunctionEntry entry = make_entry(kEa, 20, abi);
        expect_failure_v2_write_read("V2 write-read rejects ret_imm 4",
                                     entry, target, kEa, kCodeAbi,
                                     std::nullopt, "Callee cleanup");
    }
    {
        abi::GuestAbi abi = v2_write_read_abi();
        abi.cleanup.normal_ret_count = 2;
        const abi::FunctionEntry entry = make_entry(kEa, 20, abi);
        expect_failure_v2_write_read("V2 write-read rejects two returns",
                                     entry, target, kEa, kCodeAbi,
                                     std::nullopt, "normal_ret_count");
    }
    // Negative: ABI must declare exactly two I32 stack params.
    {
        abi::GuestAbi abi = v2_write_read_abi();
        abi.params.resize(1);
        abi.params_count = 1;
        const abi::FunctionEntry entry = make_entry(kEa, 20, abi);
        expect_failure_v2_write_read("V2 write-read rejects one stack param",
                                     entry, target, kEa, kCodeAbi,
                                     std::nullopt, "exactly two");
    }
    // Negative: code ret_imm must agree with the ABI (ret 4 vs 8).
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 20, v2_write_read_abi());
        expect_failure_v2_write_read(
            "V2 write-read code ret 4", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B,
             0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D, 0xC2, 0x04, 0x00},
            kEa, kCodeForm, kEa + 17u, "ret_imm_bytes == 8");
    }
    // Negative: general read, memory write, branch, call, EBX, non-zeroing
    // xor, missing ret.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 12, v2_write_read_abi());
        expect_failure_v2_write_read(
            "V2 write-read branch", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0x5D, 0xC2,
             0x08, 0x00},
            kEa, kCodeForm, kEa + 6u, "branches");
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 15, v2_write_read_abi());
        expect_failure_v2_write_read(
            "V2 write-read call", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xE8, 0x00, 0x00, 0x00,
             0x00, 0x5D, 0xC2, 0x08, 0x00},
            kEa, kCodeOpUnclassified, kEa + 6u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 9, v2_write_read_abi());
        expect_failure_v2_write_read(
            "V2 write-read EBX destination", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0xD8, 0x5D, 0xC2, 0x08, 0x00},
            kEa, kCodeForm, kEa + 3u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 20, v2_write_read_abi());
        expect_failure_v2_write_read(
            "V2 write-read non-zeroing xor", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B,
             0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC1, 0x5D, 0xC2, 0x08, 0x00},
            kEa, kCodeForm, kEa + 14u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 17, v2_write_read_abi());
        expect_failure_v2_write_read(
            "V2 write-read missing ret", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x48, 0x0C, 0x8B,
             0x55, 0x0C, 0x89, 0x0A, 0x33, 0xC0, 0x5D},
            kEa, kCodeForm, std::nullopt, "no ret");
    }
}

void test_v2_simple_frame_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xC0, 0xA0, 0x33,
        0xD2, 0xF7, 0x75, 0x0C, 0x5D, 0xC3};

    // Positive: the real target's sequence with a base-first host signature
    // (base + two host u32 guest parameters) and
    // the div helper. No guest stack/register is emitted.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 16, v2_abi());
        const LeafCodegenResult result =
            expect_ok_v2("V2 target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1);");
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 simple-frame leaf; host "
            "params from stack args; no guest stack)\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1) {\n"
            "    const u32 v0 = a0;\n"
            "    const u32 v1 = (v0 + 0xffffffa0u);\n"
            "    const u32 v2 = 0u;\n"
            "    const age::engine::rt::U32DivResult v3 = "
            "age::engine::rt::div_u32_zero_edx(v1, a1);\n"
            "    const u32 v4 = v3.quotient;\n"
            "    const u32 v5 = v3.remainder;\n"
            "    return v4;\n"
            "}";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("div_u32_zero_edx") != std::string::npos);
        CHECK(result.definition.find("v3.remainder") != std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_simple_frame_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Negative: V1 zero-param ABI is not the V2 shape.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 16, leaf_abi());
        expect_failure_v2("V2 ABI with zero params", entry, target, kEa,
                          kCodeAbi, std::nullopt, "two I32 stack");
    }
    // Negative: params_count/params mismatch.
    {
        abi::GuestAbi abi = v2_abi();
        abi.params_count = 1;
        const abi::FunctionEntry entry = make_entry(kEa, 16, abi);
        expect_failure_v2("V2 params_count mismatch", entry, target, kEa,
                          kCodeAbi, std::nullopt, "two I32 stack");
    }
    // Negative: wrong second stack_off.
    {
        abi::GuestAbi abi = v2_abi();
        abi.params[1].loc.stack_off = 8;
        const abi::FunctionEntry entry = make_entry(kEa, 16, abi);
        expect_failure_v2("V2 wrong stack_off", entry, target, kEa, kCodeAbi,
                          std::nullopt, "Stack(stack_off 4");
    }
    // Negative: non-I32 param.
    {
        abi::GuestAbi abi = v2_abi();
        abi.params[0].cls = abi::AbiClass::I64;
        const abi::FunctionEntry entry = make_entry(kEa, 16, abi);
        expect_failure_v2("V2 non-I32 param", entry, target, kEa, kCodeAbi,
                          std::nullopt, "I32");
    }
    // Negative: InMemory arg area.
    {
        abi::GuestAbi abi = v2_abi();
        abi.arg_area_mode = abi::ArgAreaMode::InMemory;
        const abi::FunctionEntry entry = make_entry(kEa, 16, abi);
        expect_failure_v2("V2 InMemory ABI", entry, target, kEa, kCodeAbi,
                          std::nullopt, "ArgAreaMode::Direct");
    }
    // Negative: non-Caller cleanup.
    {
        abi::GuestAbi abi = v2_abi();
        abi.cleanup.owner = abi::CleanupOwner::Callee;
        const abi::FunctionEntry entry = make_entry(kEa, 16, abi);
        expect_failure_v2("V2 Callee cleanup", entry, target, kEa, kCodeAbi,
                          std::nullopt, "Caller cleanup");
    }
    // Negative: this_unused false.
    {
        abi::GuestAbi abi = v2_abi();
        abi.this_unused = false;
        const abi::FunctionEntry entry = make_entry(kEa, 16, abi);
        expect_failure_v2("V2 this_unused false", entry, target, kEa, kCodeAbi,
                          std::nullopt, "this_unused");
    }
    // Negative: non-standard frame.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_abi());
        expect_failure_v2("V2 sub esp frame", entry,
                          {0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x8B, 0x45,
                           0x08, 0x5D, 0xC3},
                          kEa, kCodeForm, kEa + 3);
    }
    // Negative: memory write.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_abi());
        expect_failure_v2("V2 memory write", entry,
                          {0x55, 0x89, 0xE5, 0x89, 0x45, 0x08, 0x5D, 0xC3},
                          kEa, kCodeEsp, kEa + 3);
    }
    // Negative: byte movzx belongs only to the V2 memory scope.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 9, v2_abi());
        expect_failure_v2("V2 simple frame movzx", entry,
                          {0x55, 0x8B, 0xEC, 0x0F, 0xB6, 0x41, 0x04, 0x5D,
                           0xC3},
                          kEa, kCodeForm, kEa + 3);
    }
    // Negative: div with a defined but non-zero EDX high half.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 16, v2_abi());
        expect_failure_v2("V2 div with non-zero EDX", entry,
                          {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0xBA, 0x01,
                           0x00, 0x00, 0x00, 0xF7, 0x75, 0x0C, 0x5D, 0xC3},
                          kEa, kCodeForm, kEa + 11, "EDX");
    }
    // Negative: div with undefined EDX (missing high half).
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_abi());
        expect_failure_v2("V2 div without EDX", entry,
                          {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0xF7, 0x75,
                           0x0C, 0x5D, 0xC3},
                          kEa, kCodeUndef, kEa + 6, "EDX");
    }
    // Negative: stack read not mapped to a declared ABI param.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_abi());
        expect_failure_v2("V2 stack read outside ABI", entry,
                          {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x10, 0x5D, 0xC3},
                          kEa, kCodeLayout, kEa + 3, "does not map");
    }
    // Negative: undefined EAX at div.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_abi());
        expect_failure_v2("V2 div undefined EAX", entry,
                          {0x55, 0x89, 0xE5, 0x31, 0xD2, 0xF7, 0x75, 0x08,
                           0x5D, 0xC3},
                          kEa, kCodeUndef, kEa + 5, "EAX");
    }
    // Negative: undefined EAX at ret.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_abi());
        expect_failure_v2("V2 ret without EAX", entry,
                          {0x55, 0x89, 0xE5, 0x8B, 0x4D, 0x08, 0x5D, 0xC3},
                          kEa, kCodeUndef, kEa + 7, "EAX");
    }
    // Negative: ret before pop ebp.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, v2_abi());
        expect_failure_v2("V2 ret before pop ebp", entry,
                          {0x55, 0x89, 0xE5, 0xC3}, kEa, kCodeForm, kEa + 3);
    }
    // Negative: missing ret.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 4, v2_abi());
        expect_failure_v2("V2 missing ret", entry,
                          {0x55, 0x89, 0xE5, 0x5D}, kEa, kCodeForm,
                          std::nullopt, "no ret");
    }
}

void test_v2_memory_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x8B, 0x55,
        0x0C, 0x8B, 0x02, 0x8B, 0x09, 0x2B, 0x08, 0x8B, 0xC1, 0x5D,
        0xC3};

    // Positive: the real target's 21-byte sequence. General reads must go
    // through the 04 memory helper; no guest stack/pointer is emitted.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 21, v2_abi());
        const LeafCodegenResult result =
            expect_ok_v2_memory("V2 memory target sequence", entry, target,
                                kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1);");
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 memory simple-frame leaf; "
            "host params from stack args; guest memory reads via "
            "age::engine::mem::rd32; no guest stack)\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1) {\n"
            "    const u32 v0 = a0;\n"
            "    const u32 v1 = age::engine::mem::rd32(base, v0);\n"
            "    const u32 v2 = a1;\n"
            "    const u32 v3 = age::engine::mem::rd32(base, v2);\n"
            "    const u32 v4 = age::engine::mem::rd32(base, v1);\n"
            "    const u32 v5 = age::engine::mem::rd32(base, v3);\n"
            "    const u32 v6 = (v4 - v5);\n"
            "    const u32 v7 = v6;\n"
            "    return v7;\n"
            "}";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("reinterpret_cast") ==
              std::string::npos);
        CHECK(result.definition.find("memcpy") == std::string::npos);
        CHECK(result.definition.find("flags") == std::string::npos);
        CHECK(result.definition.find("age::engine::mem::rd32(base, ") !=
              std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_memory_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: non-zero base+disp EA and a wrapped negative displacement.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_abi());
        const LeafCodegenResult result = expect_ok_v2_memory(
            "V2 memory base+disp read", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x40, 0x04, 0x5D,
             0xC3},
            kEa);
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 memory simple-frame leaf; "
            "host params from stack args; guest memory reads via "
            "age::engine::mem::rd32; no guest stack)\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0, u32 a1) {\n"
            "    const u32 v0 = a0;\n"
            "    const u32 v1 = (v0 + 0x00000004u);\n"
            "    const u32 v2 = age::engine::mem::rd32(base, v1);\n"
            "    return v2;\n"
            "}";
        CHECK(result.definition == expected);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 11, v2_abi());
        const LeafCodegenResult result = expect_ok_v2_memory(
            "V2 memory negative disp wraps as u32", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x40, 0xFC, 0x5D,
             0xC3},
            kEa);
        CHECK(result.definition.find("(v0 + 0xfffffffcu)") !=
              std::string::npos);
    }

    // Positive: memory-source arithmetic (sub ecx,[eax+4]).
    {
        const abi::FunctionEntry entry = make_entry(kEa, 16, v2_abi());
        const LeafCodegenResult result = expect_ok_v2_memory(
            "V2 memory-source sub", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x2B,
             0x48, 0x04, 0x8B, 0xC1, 0x5D, 0xC3},
            kEa);
        CHECK(result.definition.find("age::engine::mem::rd32(base, ") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "const u32 v3 = age::engine::mem::rd32(base, v2);") !=
              std::string::npos);
        CHECK(result.definition.find("const u32 v4 = (v1 - v3);") !=
              std::string::npos);
    }

    // Positive: the real getter target 0x4D7090 sequence (synthetic EA):
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
    // movzx eax, byte ptr [ecx+4]; pop ebp; ret
    // Base first plus one host u32 guest parameter; the 32-bit read uses rd32
    // and the movzx byte
    // read uses rd8 with an explicit u32 zero extension.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 14, v2_memory_one_abi());
        const LeafCodegenResult result = expect_ok_v2_memory(
            "V2 memory getter target sequence", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x0F, 0xB6,
             0x41, 0x04, 0x5D, 0xC3},
            kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 memory simple-frame leaf; "
            "host params from stack args; guest memory reads via "
            "age::engine::mem::rd32/rd8; no guest stack)\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0) {\n"
            "    const u32 v0 = a0;\n"
            "    const u32 v1 = age::engine::mem::rd32(base, v0);\n"
            "    const u32 v2 = (v1 + 0x00000004u);\n"
            "    const u32 v3 = static_cast<u32>(age::engine::mem::rd8(base, v2));\n"
            "    return v3;\n"
            "}";
        CHECK(result.definition == expected);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("a1") == std::string::npos);
        CHECK(result.definition.find("age::engine::mem::rd8(base, ") !=
              std::string::npos);
        CHECK(result.definition.find("age::engine::mem::rd32(base, ") !=
              std::string::npos);
        CHECK(result.definition.find("flags") == std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                                       0x8B, 0x08, 0x0F, 0xB6, 0x41, 0x04,
                                       0x5D, 0xC3};
        CHECK(codegen::generate_v2_memory_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive: movzx with a zero displacement and no 32-bit general read;
    // only rd8 is mentioned in the generated comment.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 11, v2_memory_one_abi());
        const LeafCodegenResult result = expect_ok_v2_memory(
            "V2 memory movzx byte [base]", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x0F, 0xB6, 0x00, 0x5D,
             0xC3},
            kEa);
        const std::string expected =
            "// guest fn 0x00401000 (probe-only V2 memory simple-frame leaf; "
            "host params from stack args; guest memory reads via "
            "age::engine::mem::rd8; no guest stack)\n"
            "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0) {\n"
            "    const u32 v0 = a0;\n"
            "    const u32 v1 = static_cast<u32>(age::engine::mem::rd8(base, v0));\n"
            "    return v1;\n"
            "}";
        CHECK(result.definition == expected);
    }

    // Negative: the V2 memory scope has no div, memory writes, branches,
    // calls, indexed/narrow reads, or writes outside EAX/ECX/EDX.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 16, v2_abi());
        expect_failure_v2_memory(
            "V2 memory div", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x31,
             0xD2, 0xF7, 0x75, 0x0C, 0x5D, 0xC3},
            kEa, kCodeForm, kEa + 11, "div");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_abi());
        expect_failure_v2_memory("V2 memory memory write", entry,
                                 {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x89,
                                  0x08, 0x5D, 0xC3},
                                 kEa, kCodeForm, kEa + 6, "memory writes");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 7, v2_abi());
        expect_failure_v2_memory("V2 memory branch", entry,
                                 {0x55, 0x89, 0xE5, 0xEB, 0x00, 0x5D, 0xC3},
                                 kEa, kCodeForm, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_abi());
        expect_failure_v2_memory(
            "V2 memory call", entry,
            {0x55, 0x89, 0xE5, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3},
            kEa, kCodeOpUnclassified, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 12, v2_abi());
        expect_failure_v2_memory(
            "V2 memory indexed read", entry,
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4C, 0x88, 0x04,
             0x5D, 0xC3},
            kEa, kCodeForm, kEa + 6);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_abi());
        expect_failure_v2_memory("V2 memory narrow read", entry,
                                 {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8A,
                                  0x08, 0x5D, 0xC3},
                                 kEa, kCodeForm, kEa + 6);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 9, v2_memory_one_abi());
        expect_failure_v2_memory(
            "V2 memory movzx word read", entry,
            {0x55, 0x8B, 0xEC, 0x0F, 0xB7, 0x41, 0x04, 0x5D, 0xC3}, kEa,
            kCodeForm, kEa + 3);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 8, v2_memory_one_abi());
        expect_failure_v2_memory(
            "V2 memory movzx into EBX", entry,
            {0x55, 0x8B, 0xEC, 0x0F, 0xB6, 0x18, 0x5D, 0xC3}, kEa,
            kCodeForm, kEa + 3);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_abi());
        expect_failure_v2_memory("V2 memory write EBX in memory form", entry,
                                 {0x55, 0x89, 0xE5, 0x8B, 0x5D, 0x08, 0x5D,
                                  0xC3},
                                 kEa, kCodeForm, kEa + 3);
    }
    // Negative: general memory read base must be defined.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 10, v2_abi());
        expect_failure_v2_memory(
            "V2 memory undefined base", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C, 0x8B, 0x08, 0x5D, 0xC3},
            kEa, kCodeUndef, kEa + 6, "EAX");
    }
    // Negative: stack read outside the declared ABI.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 8, v2_abi());
        expect_failure_v2_memory("V2 memory stack read outside ABI", entry,
                                 {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x10, 0x5D,
                                  0xC3},
                                 kEa, kCodeLayout, kEa + 3, "does not map");
    }
    // Negative: V1 zero-param ABI is not the V2 memory shape.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 21, leaf_abi());
        expect_failure_v2_memory("V2 memory ABI with zero params", entry,
                                 target, kEa, kCodeAbi, std::nullopt,
                                 "two I32 stack");
    }
}

void test_div_helper() {
    using age::engine::rt::U32DivResult;
    U32DivResult r{0xDEADBEEFu, 0xDEADBEEFu};
    CHECK(age::engine::rt::div_u32_zero_edx_ok(0xC0u, 3u, &r));
    CHECK(r.quotient == 0x40u);
    CHECK(r.remainder == 0u);
    r = {0xDEADBEEFu, 0xDEADBEEFu};
    CHECK(age::engine::rt::div_u32_zero_edx_ok(0xA0u, 7u, &r));
    CHECK(r.quotient == 0x16u);
    CHECK(r.remainder == 6u);
    r = {0, 0};
    CHECK(age::engine::rt::div_u32_zero_edx_ok(0xFFFFFFFFu, 1u, &r));
    CHECK(r.quotient == 0xFFFFFFFFu);
    CHECK(r.remainder == 0u);
    // Unsigned semantics: 0xFFFFFFFF / 0xFFFFFFFF = 1, not -1/-1 style host
    // signed behaviour.
    CHECK(age::engine::rt::div_u32_zero_edx_ok(0xFFFFFFFFu, 0xFFFFFFFFu, &r));
    CHECK(r.quotient == 1u);
    CHECK(r.remainder == 0u);
    // Divisor zero: the pure check reports false and does not write *out; the
    // public helper turns this into an explicit trap instead of host UB.
    r = {0x12345678u, 0x9ABCDEF0u};
    CHECK(!age::engine::rt::div_u32_zero_edx_ok(0x40u, 0u, &r));
    CHECK(r.quotient == 0x12345678u);
    CHECK(r.remainder == 0x9ABCDEF0u);
    const U32DivResult normal =
        age::engine::rt::div_u32_zero_edx(0x120u - 0x60u, 3u);
    CHECK(normal.quotient == 0x40u);
    CHECK(normal.remainder == 0u);
}

bool call_generate_v2_this(const abi::FunctionEntry& entry,
                           std::initializer_list<u8> bytes, guest_ea code_base,
                           LeafCodegenResult* out, Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_this_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_this(const char* label,
                                    const abi::FunctionEntry& entry,
                                    std::initializer_list<u8> bytes,
                                    guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_this(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this success, got code=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_this(const char* label,
                                  const abi::FunctionEntry& entry,
                                  std::initializer_list<u8> bytes,
                                  guest_ea code_base, const char* expected_code,
                                  std::optional<guest_ea> expected_insn_ea,
                                  const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_this(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this failure code=%s, but generation "
                     "succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 this code=%s, got code=%s form=%s "
                     "reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_this_codegen() {
    const std::initializer_list<u8> target = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89, 0x81,
        0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00, 0x00, 0x5D,
        0xC2, 0x08, 0x00,
    };

    // Positive: real 25-byte thiscall setter target. Base-first mutable
    // signature with the guest this pointer next (this_ptr), then the two host
    // guest stack arguments. Two wr32 stores at this+0x150/0x154 based on
    // r_ecx, return a0 (r_eax). No guest stack/cleanup emission, no guest
    // memory reads, no flags local, no branches.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 25, v2_this_abi());
        CHECK(entry.abi.params_count == 3);
        CHECK(entry.abi.params.size() == 3);
        if (entry.abi.params.size() == 3) {
            CHECK(entry.abi.params[0].index == 0);
            CHECK(entry.abi.params[0].is_this);
            CHECK(entry.abi.params[0].cls == abi::AbiClass::I32);
            CHECK(entry.abi.params[0].size == 4);
            CHECK(entry.abi.params[0].loc.kind == abi::Location::Kind::Reg);
            CHECK(entry.abi.params[0].loc.reg == abi::Reg::ECX);
            CHECK(entry.abi.params[0].loc.reg_width == 32);
            CHECK(entry.abi.params[0].loc.size == 4);
            CHECK(!entry.abi.params[1].is_this);
            CHECK(entry.abi.params[1].index == 1);
            CHECK(entry.abi.params[1].loc.stack_off == 0);
            CHECK(!entry.abi.params[2].is_this);
            CHECK(entry.abi.params[2].index == 2);
            CHECK(entry.abi.params[2].loc.stack_off == 4);
        }
        CHECK(entry.abi.this_loc.kind == abi::Location::Kind::Reg);
        CHECK(entry.abi.this_loc.reg == abi::Reg::ECX);
        CHECK(!entry.abi.this_unused);
        const LeafCodegenResult result =
            expect_ok_v2_this("V2 this target sequence", entry, target, kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 this_ptr, u32 "
              "a0, u32 a1);");
        CHECK(result.definition.find(
                  "u32 lift_fn_3_00401000(std::uint8_t* base, u32 this_ptr, "
                  "u32 a0, u32 a1) {") != std::string::npos);
        CHECK(result.definition.find("    u32 r_ecx = this_ptr;\n") !=
              std::string::npos);
        CHECK(result.definition.find("    r_eax = a0;\n") !=
              std::string::npos);
        CHECK(result.definition.find("    r_edx = a1;\n") !=
              std::string::npos);
        CHECK(result.definition.find(
                  "    age::engine::mem::wr32(base, (r_ecx + "
                  "0x00000150u), r_eax);\n") != std::string::npos);
        CHECK(result.definition.find(
                  "    age::engine::mem::wr32(base, (r_ecx + "
                  "0x00000154u), r_edx);\n") != std::string::npos);
        CHECK(result.definition.find("std::uint8_t* base") !=
              std::string::npos);
        CHECK(result.definition.find("const std::uint8_t*") ==
              std::string::npos);
        CHECK(result.definition.find("age::engine::mem::wr32") !=
              std::string::npos);
        CHECK(result.definition.find("rd32") == std::string::npos);
        CHECK(result.definition.find("rd8") == std::string::npos);
        CHECK(result.definition.find("thiscall") != std::string::npos);
        CHECK(result.definition.find("Callee cleanup") != std::string::npos);
        CHECK(result.definition.find("this_ptr") != std::string::npos);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("if (") == std::string::npos);
        CHECK(result.definition.find("goto") == std::string::npos);
        const std::size_t return_pos = result.definition.find("return r_eax;");
        CHECK(return_pos != std::string::npos);
        CHECK(result.definition.find("return r_eax;", return_pos + 1) ==
              std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_this_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Negative: ABI writes must equal facts.exit_writes.
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX)
                         .with(abi::Reg::ECX)
                         .with(abi::Reg::EDX);
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this ABI writes mismatch", entry, target,
                               kEa, kCodeAbi, std::nullopt, "writes");
    }
    // Negative: this must be a live ECX register parameter, not unused and
    // not a stack parameter / another register.
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.this_unused = true;
        abi.this_loc = abi::Location{};
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects this_unused", entry, target,
                               kEa, kCodeAbi, std::nullopt, "this_loc");
    }
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.this_loc.reg = abi::Reg::EDX;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects EDX this", entry, target, kEa,
                               kCodeAbi, std::nullopt, "ECX");
    }
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.this_loc.reg_width = 16;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects 16-bit this", entry, target,
                               kEa, kCodeAbi, std::nullopt, "ECX");
    }
    // Negative: cleanup must be Callee with ret_imm 8 and one return.
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.cleanup.owner = abi::CleanupOwner::Caller;
        abi.cleanup.ret_imm_bytes = 0;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects Caller cleanup", entry, target,
                               kEa, kCodeAbi, std::nullopt, "Callee cleanup");
    }
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.cleanup.ret_imm_bytes = 4;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects ret_imm 4", entry, target, kEa,
                               kCodeAbi, std::nullopt, "Callee cleanup");
    }
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.cleanup.normal_ret_count = 2;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects two returns", entry, target,
                               kEa, kCodeAbi, std::nullopt, "normal_ret_count");
    }
    // Negative: ABI must declare the ECX this param plus two I32 stack params
    // (params_count=3); a 2-param shape is the stdcall shape and is rejected.
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.params.resize(2);
        abi.params_count = 2;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects one stack param", entry, target,
                               kEa, kCodeAbi, std::nullopt, "params_count=3");
    }
    // Negative: params[0] must actually be the this param (is_this=true and
    // Register ECX), not merely this_loc.
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.params[0].is_this = false;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects params[0] not this", entry,
                               target, kEa, kCodeAbi, std::nullopt,
                               "params[0] must be the ECX this");
    }
    {
        abi::GuestAbi abi = v2_this_abi();
        abi.params[0].loc.reg = abi::Reg::EDX;
        const abi::FunctionEntry entry = make_entry(kEa, 25, abi);
        expect_failure_v2_this("V2 this rejects params[0] non-ECX", entry,
                               target, kEa, kCodeAbi, std::nullopt,
                               "params[0] must be the ECX this");
    }
    // Negative: code ret_imm must agree with the ABI (ret 4 vs 8).
    {
        const abi::FunctionEntry entry = make_entry(kEa, 25, v2_this_abi());
        expect_failure_v2_this(
            "V2 this code ret 4", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89,
             0x81, 0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00,
             0x00, 0x5D, 0xC2, 0x04, 0x00},
            kEa, kCodeForm, kEa + 22u, "ret_imm_bytes == 8");
    }
    // Negative: branch, call, unknown op, general read, EBX, missing ret.
    {
        const abi::FunctionEntry entry = make_entry(kEa, 12, v2_this_abi());
        expect_failure_v2_this(
            "V2 this branch", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xEB, 0x00, 0x5D, 0xC2,
             0x08, 0x00},
            kEa, kCodeForm, kEa + 6u, "branches");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 12, v2_this_abi());
        expect_failure_v2_this(
            "V2 this call", entry,
            {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC2,
             0x08, 0x00},
            kEa, kCodeOpUnclassified, kEa + 3u);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 13, v2_this_abi());
        expect_failure_v2_this(
            "V2 this unknown op", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x0F, 0xAF, 0xC1, 0x5D, 0xC2,
             0x08, 0x00},
            kEa, kCodeOpUnclassified, kEa + 6u);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 12, v2_this_abi());
        expect_failure_v2_this(
            "V2 this general read", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x08, 0x5D, 0xC2,
             0x08, 0x00},
            kEa, kCodeForm, kEa + 6u, "general guest memory reads are rejected");
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 9, v2_this_abi());
        expect_failure_v2_this(
            "V2 this EBX destination", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0xD8, 0x5D, 0xC2, 0x08, 0x00}, kEa,
            kCodeForm, kEa + 3u);
    }
    {
        const abi::FunctionEntry entry = make_entry(kEa, 22, v2_this_abi());
        expect_failure_v2_this(
            "V2 this missing ret", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89,
             0x81, 0x50, 0x01, 0x00, 0x00, 0x89, 0x91, 0x54, 0x01, 0x00,
             0x00, 0x5D},
            kEa, kCodeForm, std::nullopt, "no ret");
    }
    // Negative: the body must use ECX (this) as the store base and have two
    // ECX-based stores; codegen re-runs the facts analyzer.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 27, v2_this_abi());
        expect_failure_v2_this(
            "V2 this store base EDX", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0xC9, 0x8B, 0x45, 0x08, 0x8B, 0x55,
             0x0C, 0x89, 0x82, 0x50, 0x01, 0x00, 0x00, 0x89, 0x92, 0x54,
             0x01, 0x00, 0x00, 0x5D, 0xC2, 0x08, 0x00},
            kEa, kCodeForm, std::nullopt, "ECX this pointer");
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 19, v2_this_abi());
        expect_failure_v2_this(
            "V2 this one store", entry,
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x55, 0x0C, 0x89,
             0x81, 0x50, 0x01, 0x00, 0x00, 0x5D, 0xC2, 0x08, 0x00},
            kEa, kCodeForm, std::nullopt,
            "exactly two 32-bit general guest memory writes");
    }
}

bool call_generate_v2_fastcall(const abi::FunctionEntry& entry,
                               std::initializer_list<u8> bytes,
                               guest_ea code_base, LeafCodegenResult* out,
                               Diagnostic* diagnostic) {
    const std::vector<u8> code(bytes.begin(), bytes.end());
    return codegen::generate_v2_fastcall_function(
        entry, std::span<const u8>(code.data(), code.size()), code_base, out,
        diagnostic);
}

LeafCodegenResult expect_ok_v2_fastcall(const char* label,
                                        const abi::FunctionEntry& entry,
                                        std::initializer_list<u8> bytes,
                                        guest_ea code_base) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    diagnostic.code = "sentinel.diagnostic";
    const bool ok =
        call_generate_v2_fastcall(entry, bytes, code_base, &out, &diagnostic);
    if (!ok) {
        std::fprintf(
            stderr,
            "FAIL %s: expected V2 fastcall success, got code=%s reason=%s\n",
            label, diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
        return out;
    }
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(!out.symbol.empty());
    CHECK(!out.declaration.empty());
    CHECK(!out.definition.empty());
    CHECK(out.definition.find("g_base") == std::string::npos);
    CHECK(out.definition.find("set_base") == std::string::npos);
    return out;
}

Diagnostic expect_failure_v2_fastcall(
    const char* label, const abi::FunctionEntry& entry,
    std::initializer_list<u8> bytes, guest_ea code_base,
    const char* expected_code, std::optional<guest_ea> expected_insn_ea,
    const char* reason_substring = nullptr) {
    LeafCodegenResult out = sentinel_result();
    Diagnostic diagnostic;
    const bool ok =
        call_generate_v2_fastcall(entry, bytes, code_base, &out, &diagnostic);
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall failure code=%s, but "
                     "generation succeeded\n",
                     label, expected_code);
        ++g_failures;
        return diagnostic;
    }
    CHECK(out.symbol == "sentinel.symbol");
    CHECK(out.declaration == "sentinel.declaration");
    CHECK(out.definition == "sentinel.definition");
    CHECK(diagnostic.schema_version == 1);
    CHECK(diagnostic.phase == "emit");
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr,
                     "FAIL %s: expected V2 fastcall code=%s, got code=%s "
                     "form=%s reason=%s\n",
                     label, expected_code, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "(none)",
                     diagnostic.reason.c_str());
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.severity == "error");
    CHECK(diagnostic.fn_ea.has_value());
    if (diagnostic.fn_ea.has_value()) {
        CHECK(diagnostic.fn_ea.value() == entry.ea);
    }
    CHECK(diagnostic.form.has_value() && !diagnostic.form->empty());
    CHECK(!diagnostic.reason.empty());
    if (reason_substring != nullptr) {
        if (diagnostic.reason.find(reason_substring) == std::string::npos) {
            std::fprintf(stderr,
                         "FAIL %s: reason '%s' does not contain '%s'\n", label,
                         diagnostic.reason.c_str(), reason_substring);
        }
        CHECK(diagnostic.reason.find(reason_substring) != std::string::npos);
    }
    if (expected_insn_ea.has_value()) {
        CHECK(diagnostic.insn_ea.has_value());
        if (diagnostic.insn_ea.has_value()) {
            CHECK(diagnostic.insn_ea.value() == expected_insn_ea.value());
        }
    }
    return diagnostic;
}

void test_v2_fastcall_codegen() {
    const std::initializer_list<u8> target = {
        0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83,
        0xE2, 0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5, 0xC3,
    };

    // Positive: real 18-byte popcount target. Base-first host signature with
    // the one ECX register parameter as a0, CFG loop labels/goto, ZF live only
    // at test/shr, logical SHR, no EBP/ESP/guest stack/guest memory/g_base.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        CHECK(entry.abi.params_count == 1);
        CHECK(entry.abi.params.size() == 1);
        if (entry.abi.params.size() == 1) {
            CHECK(entry.abi.params[0].index == 0);
            CHECK(!entry.abi.params[0].is_this);
            CHECK(entry.abi.params[0].cls == abi::AbiClass::I32);
            CHECK(entry.abi.params[0].size == 4);
            CHECK(entry.abi.params[0].loc.kind == abi::Location::Kind::Reg);
            CHECK(entry.abi.params[0].loc.reg == abi::Reg::ECX);
            CHECK(entry.abi.params[0].loc.reg_width == 32);
            CHECK(entry.abi.params[0].loc.size == 4);
        }
        CHECK(!entry.abi.this_unused);
        CHECK(entry.abi.this_loc.kind == abi::Location::Kind::None);
        CHECK(entry.abi.cleanup.owner == abi::CleanupOwner::Caller);
        CHECK(entry.abi.cleanup.ret_imm_bytes == 0);
        const LeafCodegenResult result =
            expect_ok_v2_fastcall("V2 fastcall target sequence", entry, target,
                                   kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        CHECK(result.definition.find(
                  "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0) {") !=
              std::string::npos);
        CHECK(result.definition.find("    u32 r_ecx = a0;\n") !=
              std::string::npos);
        CHECK(result.definition.find("    u32 r_eax = 0u;\n") !=
              std::string::npos);
        CHECK(result.definition.find("    u32 r_edx = 0u;\n") !=
              std::string::npos);
        CHECK(result.definition.find("    bool f_zf = false;\n") !=
              std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf = ((r_ecx & r_ecx) == 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("const u32 t0 = (r_ecx >> 1);") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf = (t0 == 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("L_00401000:") != std::string::npos);
        CHECK(result.definition.find("L_00401006:") != std::string::npos);
        CHECK(result.definition.find("L_00401011:") != std::string::npos);
        CHECK(result.definition.find(
                  "if (f_zf) goto L_00401011;") != std::string::npos);
        CHECK(result.definition.find(
                  "if (!f_zf) goto L_00401006;") != std::string::npos);
        CHECK(result.definition.find("age::engine::mem") ==
              std::string::npos);
        CHECK(result.definition.find("rd32") == std::string::npos);
        CHECK(result.definition.find("rd8") == std::string::npos);
        CHECK(result.definition.find("this_ptr") == std::string::npos);
        CHECK(result.definition.find("ebp") == std::string::npos);
        CHECK(result.definition.find("esp") == std::string::npos);
        CHECK(result.definition.find("fastcall") != std::string::npos);
        const std::size_t return_pos = result.definition.find("return r_eax;");
        CHECK(return_pos != std::string::npos);
        CHECK(result.definition.find("return r_eax;", return_pos + 1) ==
              std::string::npos);

        // Determinism.
        LeafCodegenResult second;
        Diagnostic diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_fastcall_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &second, &diagnostic));
        CHECK(second.symbol == result.symbol);
        CHECK(second.declaration == result.declaration);
        CHECK(second.definition == result.definition);
    }

    // Positive (0-stack thiscall-equivalent metadata): same single-ECX params
    // (is_this=false), this_unused=false, informational this_loc Register ECX.
    // It is the same ABI and must generate identical snippets/signature.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.this_loc.kind = abi::Location::Kind::Reg;
        abi.this_loc.reg = abi::Reg::ECX;
        abi.this_loc.reg_hi = abi::Reg::NONE;
        abi.this_loc.reg_width = 32;
        abi.this_loc.stack_off = 0;
        abi.this_loc.size = 4;
        abi.this_unused = false;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        const LeafCodegenResult equiv_result = expect_ok_v2_fastcall(
            "V2 fastcall 0-stack thiscall-equivalent metadata", entry, target,
            kEa);
        const abi::FunctionEntry canonical =
            make_entry(kEa, 18, v2_fastcall_abi());
        LeafCodegenResult canonical_result;
        Diagnostic canonical_diagnostic;
        const std::vector<u8> bytes(target);
        CHECK(codegen::generate_v2_fastcall_function(
            canonical, std::span<const u8>(bytes.data(), bytes.size()), kEa,
            &canonical_result, &canonical_diagnostic));
        CHECK(equiv_result.symbol == canonical_result.symbol);
        CHECK(equiv_result.declaration == canonical_result.declaration);
        CHECK(equiv_result.definition == canonical_result.definition);
    }

    // Positive (CF liveness): mov eax,ecx; test ecx,ecx; jb ret; ret. Only CF
    // is consumed (CF from test), so f_cf is materialized and f_zf is not.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 7, abi);
        const LeafCodegenResult result = expect_ok_v2_fastcall(
            "V2 fastcall CF-only branch", entry,
            {0x89, 0xC8, 0x85, 0xC9, 0x72, 0x00, 0xC3}, kEa);
        CHECK(result.definition.find("    bool f_cf = false;\n") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf") == std::string::npos);
        CHECK(result.definition.find("f_cf = false;") != std::string::npos);
        CHECK(result.definition.find("if (f_cf) goto") != std::string::npos);
        CHECK(result.definition.find("r_eax = r_ecx;") != std::string::npos);
    }

    // Positive (SHR count 0): the masked count is zero, so SHR emits no
    // register/flag write and jnz consumes the ZF from the earlier test.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 10, abi);
        const LeafCodegenResult result = expect_ok_v2_fastcall(
            "V2 fastcall SHR count zero", entry,
            {0x85, 0xC9, 0xC1, 0xE9, 0x00, 0x75, 0x00, 0x33, 0xC0, 0xC3},
            kEa);
        CHECK(result.definition.find("    bool f_zf = false;\n") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf = ((r_ecx & r_ecx) == 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("r_ecx >>") == std::string::npos);
        CHECK(result.definition.find("f_zf = (t") == std::string::npos);
        CHECK(result.definition.find("if (!f_zf) goto") != std::string::npos);
    }

    // ABI negative cases: this/this_unused/params/cleanup/ret/writes.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall ABI writes mismatch", entry, target, kEa,
            kCodeAbi, std::nullopt, "writes");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.this_unused = true;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects this_unused true", entry, target, kEa,
            kCodeAbi, std::nullopt, "this_unused");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.this_loc.kind = abi::Location::Kind::Reg;
        abi.this_loc.reg = abi::Reg::EDX;
        abi.this_loc.reg_width = 32;
        abi.this_loc.size = 4;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects this_loc EDX", entry, target, kEa, kCodeAbi,
            std::nullopt, "this_loc");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.params[0].is_this = true;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects params[0] this", entry, target, kEa, kCodeAbi,
            std::nullopt, "is_this=false");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.params[0].loc.reg = abi::Reg::EDX;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects params[0] EDX", entry, target, kEa, kCodeAbi,
            std::nullopt, "Register ECX");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.params_count = 2;
        abi.params.push_back(abi.params[0]);
        abi.params[1].index = 1;
        abi.params[1].loc.kind = abi::Location::Kind::Stack;
        abi.params[1].loc.reg = abi::Reg::NONE;
        abi.params[1].loc.stack_off = 0;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects two params", entry, target, kEa, kCodeAbi,
            std::nullopt, "params_count=1");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.cleanup.owner = abi::CleanupOwner::Callee;
        abi.cleanup.ret_imm_bytes = 8;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects Callee cleanup", entry, target, kEa, kCodeAbi,
            std::nullopt, "Caller cleanup");
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.ret.kind = abi::RetKind::I64;
        abi.ret.value_cls = abi::AbiClass::I64;
        abi.ret.regs = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
        abi.ret.width_bits = 64;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects I64 return", entry, target, kEa, kCodeAbi,
            std::nullopt);
    }
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.cleanup.normal_ret_count = 2;
        const abi::FunctionEntry entry = make_entry(kEa, 18, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall rejects two returns in ABI", entry, target, kEa,
            kCodeAbi, std::nullopt, "normal_ret_count 1");
    }
    // Facts/code negative cases: call, memory, frame, unknown op, flags,
    // ret imm, multiple returns, EBX/prefix, code_base mismatch.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code call", entry,
            {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0xE8, 0x00,
             0x00, 0x00, 0x00, 0xC3, 0x90, 0x90, 0x90, 0x90},
            kEa, kCodeOpUnclassified, kEa + 8u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code memory write", entry,
            {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x89, 0x01,
             0x00, 0x00, 0x00, 0x01, 0xC2, 0x00, 0x00, 0xC3},
            kEa, kCodeForm, kEa + 8u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code push ebp", entry,
            {0x55, 0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83,
             0xE2, 0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5},
            kEa, kCodeEsp, kEa);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code unknown op", entry,
            {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x0F, 0xAF, 0xC1, 0x83,
             0xE2, 0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5},
            kEa, kCodeOpUnclassified, kEa + 6u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code EBX write", entry,
            {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD8, 0x83, 0xE2,
             0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5, 0xC3},
            kEa, kCodeForm, kEa + 6u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code prefix", entry,
            {0x33, 0xC0, 0x66, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83,
             0xE2, 0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5},
            kEa, kCodeForm, kEa + 2u);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 3, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code jz before flags", entry,
            {0x74, 0x00, 0xC3}, kEa, kCodeUndef, kEa);
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 20, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code ret imm", entry,
            {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0xD1, 0x83, 0xE2,
             0x01, 0x03, 0xC2, 0xD1, 0xE9, 0x75, 0xF5, 0xC2, 0x04, 0x00},
            kEa, kCodeForm, kEa + 17u, "plain ret");
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 10, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code multiple returns", entry,
            {0x85, 0xC9, 0x74, 0x03, 0x33, 0xC0, 0xC3, 0x33, 0xC0, 0xC3},
            kEa, kCodeForm, std::nullopt, "exactly one normal return");
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 3, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code no ECX read", entry, {0x33, 0xC0, 0xC3}, kEa,
            kCodeForm, std::nullopt, "ECX as the only GPR");
    }
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 18, v2_fastcall_abi());
        const std::vector<u8> bytes(target);
        LeafCodegenResult out = sentinel_result();
        Diagnostic diagnostic;
        CHECK(!codegen::generate_v2_fastcall_function(
            entry, std::span<const u8>(bytes.data(), bytes.size()),
            kEa + 0x10u, &out, &diagnostic));
        CHECK(out.symbol == "sentinel.symbol");
        CHECK(diagnostic.code == kCodeLayout);
    }

    // Positive: real 12-byte bit-length target with inc eax. Inc is followed
    // by shr, which overwrites ZF before jnz consumes it, so inc emits a plain
    // u32+1 with no flag materialization; ZF is materialized at test and shr.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::ECX);
        const abi::FunctionEntry entry = make_entry(kEa, 12, abi);
        const LeafCodegenResult result = expect_ok_v2_fastcall(
            "V2 fastcall bit-length target with inc", entry,
            {0x33, 0xC0, 0x85, 0xC9, 0x74, 0x05, 0x40,
             0xD1, 0xE9, 0x75, 0xFB, 0xC3},
            kEa);
        CHECK(result.symbol == "age::engine::generated::lift_fn_3_00401000");
        CHECK(result.declaration ==
              "u32 lift_fn_3_00401000(std::uint8_t* base, u32 a0);");
        CHECK(result.definition.find("r_eax = (r_eax + 1u);") !=
              std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
        CHECK(result.definition.find("f_zf = ((r_ecx & r_ecx) == 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("const u32 t0 = (r_ecx >> 1);") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf = (t0 == 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("if (f_zf) goto L_0040100b;") !=
              std::string::npos);
        CHECK(result.definition.find("if (!f_zf) goto L_00401006;") !=
              std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);
    }

    // Positive: INC writes ZF and the following jz consumes it, so f_zf is
    // materialized from the incremented value. CF is untouched by INC.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        const LeafCodegenResult result = expect_ok_v2_fastcall(
            "V2 fastcall inc defines ZF", entry,
            {0x8B, 0xC1, 0x40, 0x74, 0x00, 0xC3}, kEa);
        CHECK(result.definition.find("const u32 t0 = (r_eax + 1u);") !=
              std::string::npos);
        CHECK(result.definition.find("f_zf = (t0 == 0u);") !=
              std::string::npos);
        CHECK(result.definition.find("r_eax = t0;") != std::string::npos);
        CHECK(result.definition.find("f_cf") == std::string::npos);
    }

    // Negative: INC does not write CF, so jb after inc without an earlier CF
    // definition is rejected instead of silently reading a stale CF.
    {
        abi::GuestAbi abi = v2_fastcall_abi();
        abi.writes = abi::RegSet::of(abi::Reg::EAX);
        const abi::FunctionEntry entry = make_entry(kEa, 6, abi);
        expect_failure_v2_fastcall(
            "V2 fastcall inc does not define CF", entry,
            {0x8B, 0xC1, 0x40, 0x72, 0x00, 0xC3}, kEa, kCodeUndef, kEa + 3u,
            "jcc condition");
    }
    // Negative: inc memory is outside the closed value forms.
    {
        const abi::FunctionEntry entry =
            make_entry(kEa, 5, v2_fastcall_abi());
        expect_failure_v2_fastcall(
            "V2 fastcall code inc memory", entry,
            {0x85, 0xC9, 0xFF, 0x00, 0xC3}, kEa, kCodeForm, kEa + 2u);
    }
}


}  // namespace

int main() {
    test_basic_value_chain();
    test_symbol_from_ea_only();
    test_structural_skips();
    test_ecx_edx_allowed_and_ssa();
    test_all_arithmetic_ops();
    test_immediate_sign_extension_and_wrap();
    test_zeroing_idioms();
    test_ret_imm_cleanup_metadata();
    test_abi_shape_rejections();
    test_abi_identity_and_param_count_mismatch();
    test_range_and_code_base_rejections();
    test_branch_cmp_call_memory_and_wide_rejections();
    test_undefined_reads_and_write_restrictions();
    test_missing_ret_trailing_and_empty();
    test_null_arguments();
    test_v2_simple_frame_codegen();
    test_v2_memory_codegen();
    test_v2_flag_codegen();
    test_v2_i64_codegen();
    test_v2_shift_codegen();
    test_v2_fp_codegen();
    test_v2_write_codegen();
    test_v2_write_read_codegen();
    test_v2_this_codegen();
    test_v2_fastcall_codegen();
    test_div_helper();

    std::printf("leaf_codegen probe: checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
