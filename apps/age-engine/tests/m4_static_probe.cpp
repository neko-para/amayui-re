// Module 03 M4 test-only static guards: P2 access boundary, gen/pass layering,
// canonical B3/product defaults, single zeroing lowering, no new helpers, no
// product P2/B3 enablement and top-level pure CTest registration.
//
// Pure source/CMake text scan only; synthetic, no AGE asset, no build tree
// dependence, no product link.
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef AGE_ENGINE_SOURCE_DIR
#error "AGE_ENGINE_SOURCE_DIR must be defined for the static probe"
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

std::string source_path(const std::string& relative) {
    return std::string(AGE_ENGINE_SOURCE_DIR) + "/" + relative;
}

bool read_text(const std::string& relative, std::string* out) {
    std::ifstream file(source_path(relative), std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    *out = buffer.str();
    return true;
}

// Removes // and /* */ comments while keeping string literals intact enough for
// these targeted scans.
std::string strip_comments(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool in_line = false;
    bool in_block = false;
    bool in_string = false;
    bool in_char = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';
        if (in_line) {
            if (c == '\n') {
                in_line = false;
                out.push_back(c);
            }
            continue;
        }
        if (in_block) {
            if (c == '*' && next == '/') {
                in_block = false;
                ++i;
            }
            continue;
        }
        if (in_string) {
            out.push_back(c);
            if (c == '\\' && i + 1 < text.size()) {
                out.push_back(text[++i]);
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (in_char) {
            out.push_back(c);
            if (c == '\\' && i + 1 < text.size()) {
                out.push_back(text[++i]);
            } else if (c == '\'') {
                in_char = false;
            }
            continue;
        }
        if (c == '/' && next == '/') {
            in_line = true;
            ++i;
            continue;
        }
        if (c == '/' && next == '*') {
            in_block = true;
            ++i;
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '\'') {
            in_char = true;
        }
        out.push_back(c);
    }
    return out;
}

std::string strip_cmake_line_comments(const std::string& text) {
    std::string out;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = text.find('\n', begin);
        std::string line = text.substr(
            begin, end == std::string::npos ? std::string::npos : end - begin);
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) {
            line = line.substr(0, hash);
        }
        out += line;
        if (end == std::string::npos) {
            break;
        }
        out.push_back('\n');
        begin = end + 1;
    }
    return out;
}

bool contains(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

std::size_t position(const std::string& text, const char* needle) {
    return text.find(needle);
}

std::string block_after(const std::string& text, const char* marker) {
    const std::size_t start = text.find(marker);
    if (start == std::string::npos) {
        return std::string();
    }
    std::size_t begin = text.find('(', start);
    if (begin == std::string::npos) {
        return std::string();
    }
    int depth = 0;
    for (std::size_t i = begin; i < text.size(); ++i) {
        if (text[i] == '(') {
            ++depth;
        } else if (text[i] == ')') {
            --depth;
            if (depth == 0) {
                return text.substr(begin + 1, i - begin - 1);
            }
        }
    }
    return std::string();
}

void test_cmake_layering_and_tests() {
    std::string cmake_text;
    CHECK(read_text("CMakeLists.txt", &cmake_text));
    const std::string cmake =
        strip_cmake_line_comments(strip_comments(cmake_text));
    const std::string gen = block_after(cmake, "add_library(age_engine_gen STATIC");
    const std::string pass =
        block_after(cmake, "add_library(age_engine_pass STATIC");
    const std::string build =
        block_after(cmake, "add_library(age_engine_build STATIC");
    const std::string product =
        block_after(cmake, "add_executable(age-engine");
    const std::string pass_links =
        block_after(cmake, "target_link_libraries(age_engine_pass");
    CHECK(contains(gen, "action_idiom.cpp"));
    CHECK(!contains(gen, "b3_test_profile_impl.cpp"));
    CHECK(!contains(gen, "barrier_sidecar.cpp"));
    CHECK(!contains(gen, "m1a_observer.cpp"));
    CHECK(!contains(gen, "age_engine_pass"));
    CHECK(contains(pass, "b3_test_profile_impl.cpp"));
    CHECK(contains(pass_links, "age_engine_gen"));
    CHECK(!contains(build, "age_engine_pass"));
    CHECK(!contains(product, "age_engine_pass"));
    CHECK(contains(cmake,
                   "target_link_libraries(age-engine PRIVATE age_engine_core)"));
    const std::size_t coverage_real =
        position(cmake, "add_test(NAME age-engine-03-coverage-real");
    for (const char* test :
         {"age-engine-03-m4-idiom", "age-engine-03-m4-static"}) {
        const std::size_t at =
            position(cmake, (std::string("add_test(NAME ") + test).c_str());
        CHECK(at != std::string::npos);
        CHECK(coverage_real != std::string::npos && at < coverage_real);
    }
    std::string m1a_static;
    CHECK(read_text("tests/m1a_static_probe.cpp", &m1a_static));
    CHECK(contains(m1a_static, "age-engine-03-m4-idiom"));
    CHECK(contains(m1a_static, "age-engine-03-m4-static"));
}

void test_p2_boundary_and_manifest() {
    std::string text;
    CHECK(read_text("src/codegen/action_idiom.cpp", &text));
    const std::string code = strip_comments(text);
    // Actual access boundary: Action + three analyses + Policy/versions only.
    for (const char* forbidden :
         {"view.machine(", "FunctionAnalysis", "FunctionTable", "FunctionEntry",
          "analyze_function", "analyze_cfg", "validate_instruction",
          "build_cfg", "b4_plan_bound_action", "resolve_call_plans",
          "choose_helper", "out::", "view.helpers(", "view.plans(",
          "view.validation_inputs(", "view.terminal_set(", ".forward_to"}) {
        CHECK(!contains(code, forbidden));
    }
    CHECK(contains(code, "view.action()"));
    CHECK(contains(code, "view.analyses()"));
    CHECK(contains(code, "view.versions()"));
    CHECK(contains(code, "view.policy()"));
    CHECK(contains(code, "InputDomainId::B3_PrimitiveActions"));
    CHECK(contains(code, "BarrierId::B3_PrimitiveToComposite"));
    CHECK(contains(code, "DropPolicy::NoDrop"));
    CHECK(contains(code, "PreservePolicy::MustForward"));
    CHECK(contains(code, "kRuleZeroIdiom"));
    CHECK(contains(code, "kPassP2IdiomRewrites"));
    // No EA/name selection branches.
    CHECK(!contains(code, "source.ea"));
    CHECK(!contains(code, "function_ea =="));
    // P2 main line only T/P; no drop/gap/terminal path in the rule body.
    CHECK(!contains(code, "ExplicitDrop"));
    CHECK(!contains(code, "KnownGap"));
    CHECK(!contains(code, "terminal_legal = true"));
    CHECK(!contains(code, "NoIdiomRule"));
    std::string header;
    CHECK(read_text("src/codegen/action_idiom.h", &header));
    CHECK(contains(header, "class P2IdiomRewritesPass final : public Pass"));
}

void test_ir_versions_and_zeroing_single_source() {
    std::string ir_h;
    CHECK(read_text("src/codegen/action_ir.h", &ir_h));
    const std::size_t version = ir_h.find("enum class ActionIrVersion");
    CHECK(version != std::string::npos);
    if (version != std::string::npos) {
        const std::size_t end = ir_h.find("};", version);
        const std::string body = ir_h.substr(version, end - version);
        CHECK(contains(body, "M1a = 1"));
        CHECK(contains(body, "M1b = 2"));
        CHECK(!contains(body, "= 3"));
    }
    std::string ir_cpp;
    CHECK(read_text("src/codegen/action_ir.cpp", &ir_cpp));
    CHECK(contains(ir_cpp, "action.zeroreg_unimplemented"));
    CHECK(contains(ir_cpp, "is_zeroing_intop_payload"));
    CHECK(contains(ir_cpp, "is_zeroing_intop("));
    std::string extract;
    CHECK(read_text("src/codegen/action_extract.cpp", &extract));
    CHECK(!contains(extract, "ZeroRegPayload"));
    std::string lowering;
    CHECK(read_text("src/codegen/action_lowering.cpp", &lowering));
    CHECK(contains(lowering, "emit_zero_reg"));
    CHECK(contains(lowering, "is_zeroing_intop_payload"));
    CHECK(contains(lowering, "kZeroFlagsLive"));
    std::string cpp_lowering;
    CHECK(read_text("src/codegen/action_cpp_lowering.cpp", &cpp_lowering));
    CHECK(contains(cpp_lowering, "lower.zero_flags_live"));
    CHECK(contains(cpp_lowering, "kZeroFlagsLive"));
    // No second zeroing lowering / opcode table.
    CHECK(contains(lowering, "emit_zero_reg(dst_var, needed)"));
}

void test_product_defaults_and_gen_pass_layers() {
    std::string codegen;
    CHECK(read_text("src/codegen/function_codegen.cpp", &codegen));
    const std::string code = strip_comments(codegen);
    for (const char* forbidden :
         {"initial_action", "b3_test_profile", "B3TestProfile",
          "P2IdiomRewrites", "kPassP2IdiomRewrites", "make_m4_terminal_set",
          "kM4TerminalSetVersion"}) {
        CHECK(!contains(code, forbidden));
    }
    CHECK(contains(code, "make_m1b_terminal_set"));
    CHECK(contains(code, "P6HelperSelectionPass>()"));
    CHECK(!contains(code, "P6HelperSelectionPass(kM4"));
    const std::size_t p1 = position(code, "P1MachineToActionPass");
    const std::size_t p4 = position(code, "P4CallResolutionPass");
    const std::size_t p3 = position(code, "P3PlanBindingPass");
    const std::size_t a1 = position(code, "A1ActionAnalysesPass");
    const std::size_t p5 = position(code, "P5EffectValidationPass");
    const std::size_t p6 = position(code, "P6HelperSelectionPass");
    const std::size_t p7 = position(code, "P7CppLoweringPass");
    CHECK(p1 != std::string::npos && p1 < p4 && p4 < p3 && p3 < a1 &&
          a1 < p5 && p5 < p6 && p6 < p7);
    std::string main_cpp;
    CHECK(read_text("src/entry/main.cpp", &main_cpp));
    CHECK(!contains(main_cpp, "initial_action"));
    CHECK(!contains(main_cpp, "B3TestProfile"));
    CHECK(!contains(main_cpp, "b3_test_profile"));
    std::string observer;
    CHECK(read_text("src/codegen/m1a_observer.cpp", &observer));
    CHECK(!contains(observer, "B3TestProfile"));
    CHECK(!contains(observer, "b3_test_profile"));
    std::string pipeline;
    CHECK(read_text("src/codegen/pass_pipeline.cpp", &pipeline));
    CHECK(contains(pipeline, "b3_test_profile_"));
    CHECK(contains(pipeline, "finalize_b3("));
    CHECK(contains(pipeline, "pm.initial_action_revision"));
    CHECK(contains(pipeline, "pipeline.b3_profile_mismatch"));
    const std::string pcode = strip_comments(pipeline);
    const std::size_t finalize = pcode.find("finalize_b3(");
    const std::size_t terminal =
        pcode.find("validate_terminal_use(manifest, result.coverage_items",
                   finalize == std::string::npos ? 0 : finalize);
    const std::size_t preflight =
        pcode.find("ledger_->preflight_append(execution.report",
                   finalize == std::string::npos ? 0 : finalize);
    CHECK(finalize != std::string::npos);
    CHECK(terminal != std::string::npos && finalize < terminal);
    CHECK(preflight != std::string::npos && terminal < preflight);
    CHECK(!contains(pcode, "age_engine_pass"));
    std::string ledger;
    CHECK(read_text("src/codegen/barrier_ledger.cpp", &ledger));
    const std::size_t b3 = ledger.find("BarrierId::B3_PrimitiveToComposite,\n     \"B3\"");
    const std::size_t b4 = ledger.find("BarrierId::B4_CallSiteAndPlan,", b3 + 1);
    CHECK(b3 != std::string::npos && b4 != std::string::npos);
    if (b3 != std::string::npos && b4 != std::string::npos) {
        const std::string block = ledger.substr(b3, b4 - b3);
        CHECK(contains(block, "InputDomainId::None"));
        CHECK(contains(block, "no P2/Composite pass in the pipeline"));
        CHECK(contains(block, "no P2/Composite pass in the M1b pipeline"));
        CHECK(!contains(block, "B3_PrimitiveActions"));
        CHECK(!contains(block, "kPassP2IdiomRewrites"));
        CHECK(!contains(block, "supports_manager_unaccounted = true"));
    }
    std::string sidecar_h;
    CHECK(read_text("src/codegen/barrier_sidecar.h", &sidecar_h));
    CHECK(contains(sidecar_h,
                   "const B3TestProfile* b3_test_profile = nullptr"));
    std::string gen_header_text;
    CHECK(read_text("src/codegen/b3_test_profile.h", &gen_header_text));
    const std::string gen_header = strip_comments(gen_header_text);
    CHECK(contains(gen_header, "class B3TestProfile"));
    CHECK(!contains(gen_header, "age_engine_pass"));
    CHECK(!contains(gen_header, "barrier_sidecar"));
    std::string profile_impl_h;
    CHECK(read_text("src/codegen/b3_test_profile_impl.h", &profile_impl_h));
    CHECK(contains(profile_impl_h, "class TestB3Profile final : public B3TestProfile"));
}

void test_no_new_helpers_or_second_engine() {
    std::string helpers_h;
    CHECK(read_text("src/codegen/helper_catalog.h", &helpers_h));
    const std::size_t enum_at = helpers_h.find("enum class HelperId");
    const std::size_t enum_end = helpers_h.find("};", enum_at);
    CHECK(enum_at != std::string::npos && enum_end != std::string::npos);
    if (enum_at != std::string::npos && enum_end != std::string::npos) {
        const std::string body = helpers_h.substr(enum_at, enum_end - enum_at);
        CHECK(contains(body, "MemRd32"));
        CHECK(contains(body, "MemRd8"));
        CHECK(contains(body, "MemWr32"));
        CHECK(!contains(body, "MemCpy"));
        CHECK(!contains(body, "MemMove"));
        CHECK(!contains(body, "Round"));
    }
    std::string catalog;
    CHECK(read_text("src/codegen/helper_catalog.cpp", &catalog));
    CHECK(!contains(catalog, "MemCpy"));
    CHECK(!contains(catalog, "MemMove"));
    CHECK(!contains(catalog, "Round"));
    CHECK(contains(catalog, "make_m4_terminal_set"));
    CHECK(contains(catalog, "ZeroReg"));
    std::string ir_h;
    CHECK(read_text("src/codegen/action_ir.h", &ir_h));
    CHECK(!contains(ir_h, "RepMovs"));
    CHECK(!contains(ir_h, "MemCopy"));
    CHECK(!contains(ir_h, "MemMove"));
    CHECK(!contains(ir_h, "RoundPattern"));
    std::string idiom;
    CHECK(read_text("src/codegen/action_idiom.cpp", &idiom));
    CHECK(!contains(idiom, "PassManager::"));
    CHECK(!contains(idiom, "NoIdiomRule"));
    std::string pipeline_h;
    CHECK(read_text("src/codegen/pass_pipeline.h", &pipeline_h));
    CHECK(contains(pipeline_h, "class PassManager"));
    std::string probe;
    CHECK(read_text("tests/m4_idiom_probe.cpp", &probe));
    CHECK(!contains(probe,
                    "make_unique<age::engine::codegen::P5EffectValidationPass>"));
    CHECK(contains(probe, "P4CallResolutionPass"));
    CHECK(contains(probe, "P6HelperSelectionPass"));
    CHECK(contains(probe, "P7CppLoweringPass"));
    std::string cmake;
    CHECK(read_text("CMakeLists.txt", &cmake));
    CHECK(!contains(cmake, "cfg_emitter.cpp"));
}

}  // namespace

int main() {
    test_cmake_layering_and_tests();
    test_p2_boundary_and_manifest();
    test_ir_versions_and_zeroing_single_source();
    test_product_defaults_and_gen_pass_layers();
    test_no_new_helpers_or_second_engine();
    if (g_failures != 0) {
        std::fprintf(stderr, "m4_static_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m4_static_probe: %d checks passed\n", g_checks);
    return 0;
}
