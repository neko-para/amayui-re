// Module 03 M1a-2 static source/link-boundary probe (pure read-only scan).
//
// Strips comments/string literals and checks the M1a-2 production files for
// forbidden includes/calls/global-cache patterns, product no-touch boundaries,
// PassView/PassInput shape, and the CMake link/test-tier boundaries. It is not
// a semantic proof; it only prevents obvious second-backend/global-cache or
// product-coupling regressions. Uses AGE_ENGINE_SOURCE_DIR; reads no asset.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef AGE_ENGINE_SOURCE_DIR
#error "AGE_ENGINE_SOURCE_DIR must be defined for the M1a static probe"
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

void expect(bool ok, const std::string& where, const std::string& what) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL %s: %s\n", where.c_str(), what.c_str());
        ++g_failures;
    }
}

std::string source_path(const std::string& relative) {
    return std::string(AGE_ENGINE_SOURCE_DIR) + "/" + relative;
}

bool read_text(const std::string& relative, std::string* out) {
    std::ifstream file(source_path(relative), std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    *out = stream.str();
    return true;
}

std::string strip_comments(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size();) {
        const char c = in[i];
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '/') {
            i += 2;
            while (i < in.size() && in[i] != '\n') {
                out += ' ';
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '*') {
            i += 2;
            while (i + 1 < in.size() &&
                   !(in[i] == '*' && in[i + 1] == '/')) {
                out += (in[i] == '\n' ? '\n' : ' ');
                ++i;
            }
            if (i + 1 < in.size()) {
                out += "  ";
                i += 2;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            const char quote = c;
            out += c;
            ++i;
            while (i < in.size()) {
                out += in[i];
                if (in[i] == '\\' && i + 1 < in.size()) {
                    ++i;
                    out += in[i];
                    ++i;
                    continue;
                }
                if (in[i] == quote) {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

std::string strip_comments_and_strings(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size();) {
        const char c = in[i];
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '/') {
            i += 2;
            while (i < in.size() && in[i] != '\n') {
                out += ' ';
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '*') {
            i += 2;
            while (i + 1 < in.size() &&
                   !(in[i] == '*' && in[i + 1] == '/')) {
                out += (in[i] == '\n' ? '\n' : ' ');
                ++i;
            }
            if (i + 1 < in.size()) {
                out += "  ";
                i += 2;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            const char quote = c;
            out += quote;
            ++i;
            while (i < in.size()) {
                if (in[i] == '\\' && i + 1 < in.size()) {
                    out += "  ";
                    i += 2;
                    continue;
                }
                if (in[i] == quote) {
                    out += quote;
                    ++i;
                    break;
                }
                out += (in[i] == '\n' ? '\n' : ' ');
                ++i;
            }
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

bool contains(const std::string& text, const std::string& token) {
    return text.find(token) != std::string::npos;
}

bool include_line_has(const std::string& comment_stripped,
                      const std::string& header) {
    std::istringstream stream(comment_stripped);
    std::string line;
    while (std::getline(stream, line)) {
        std::size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) {
            continue;
        }
        if (line.compare(start, 8, "#include") == 0 &&
            line.find(header) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string block_after(const std::string& text, const std::string& begin) {
    const std::size_t start = text.find(begin);
    if (start == std::string::npos) {
        return {};
    }
    std::size_t end = text.size();
    for (const char* marker : {"\nadd_library(", "\nadd_executable(",
                               "\nadd_test("}) {
        const std::size_t next = text.find(marker, start + begin.size());
        if (next != std::string::npos && next < end) {
            end = next;
        }
    }
    return text.substr(start, end - start);
}

void test_new_production_files() {
    const std::vector<std::string> files = {
        "src/codegen/pass_types.h",
        "src/codegen/action_ir.h",
        "src/codegen/action_ir.cpp",
        "src/codegen/action_extract.h",
        "src/codegen/action_extract.cpp",
        "src/codegen/action_analysis.h",
        "src/codegen/action_analysis.cpp",
        "src/codegen/analysis_store.h",
        "src/codegen/analysis_store.cpp",
        "src/codegen/module_data_ir.h",
        "src/codegen/module_data_ir.cpp",
        "src/codegen/barrier_ledger.h",
        "src/codegen/barrier_ledger.cpp",
        "src/codegen/helper_catalog.h",
        "src/codegen/helper_catalog.cpp",
        "src/codegen/pass_pipeline.h",
        "src/codegen/pass_pipeline.cpp",
        "src/codegen/m1a_observer.h",
        "src/codegen/m1a_observer.cpp",
    };
    const std::vector<std::string> forbidden_headers = {
        "cfg_emitter.h",          "out_model.h",
        "out_builder.h",          "out_writer.h",
        "function_codegen.h",     "call_plan_resolver.h",
        "abi/function_table.h",   "eh/eh_emit_plan.h",
        "threads/frame_plan.h",
    };
    const std::vector<std::string> forbidden_identifiers = {
        "out::", "CfgEmitter", "out_writer", "out_builder", "FunctionTable",
    };
    for (const std::string& file : files) {
        std::string text;
        if (!read_text(file, &text)) {
            expect(false, file, "missing production source");
            continue;
        }
        const std::string comments = strip_comments(text);
        const std::string code = strip_comments_and_strings(text);
        for (const std::string& header : forbidden_headers) {
            expect(!include_line_has(comments, header), file,
                   "forbidden include " + header);
        }
        for (const std::string& identifier : forbidden_identifiers) {
            expect(!contains(code, identifier), file,
                   "forbidden identifier " + identifier);
        }
        expect(!contains(code, "thread_local"), file,
               "thread_local cache is forbidden");
        for (const char* pattern :
             {"static std::unordered_map", "static std::map",
              "static std::vector", "static std::set",
              "static std::unordered_set"}) {
            expect(!contains(code, pattern), file,
                   std::string("static container pattern ") + pattern);
        }
        expect(!contains(code, "WinMain"), file,
               "no WinMain special-casing in production files");
        expect(!contains(code, "0x48E") && !contains(code, "0x4BA"), file,
               "no real root EA literals");
    }
    // P1/A1 implementation files do not call the analyzer/decoder/emitter
    // entry points and do not read raw instruction bytes.
    for (const std::string& file :
         {"src/codegen/action_extract.cpp", "src/codegen/action_analysis.cpp"}) {
        std::string text;
        if (!read_text(file, &text)) {
            continue;
        }
        const std::string code = strip_comments_and_strings(text);
        for (const char* token :
             {"analyze_function(", "decode_instruction(", "build_cfg(",
              "validate_instruction(", "resolve_call_plans(",
              "generate_function(", "validate_emitter_support(", ".raw"}) {
            expect(!contains(code, token), file,
                   std::string("forbidden call/field ") + token);
        }
    }
    // PassView shape: no PassInput in the header or pass implementations;
    // run(const PassView&) is the only pass entry signature.
    {
        std::string header;
        std::string p1_header;
        std::string a1_header;
        std::string a1_source;
        std::string p1_source;
        const bool ok = read_text("src/codegen/pass_pipeline.h", &header) &&
                        read_text("src/codegen/action_extract.h", &p1_header) &&
                        read_text("src/codegen/action_analysis.h", &a1_header) &&
                        read_text("src/codegen/action_analysis.cpp", &a1_source) &&
                        read_text("src/codegen/action_extract.cpp", &p1_source);
        expect(ok, "pass_pipeline.h", "readable pass headers/sources");
        if (ok) {
            const std::string header_code =
                strip_comments_and_strings(header);
            expect(!contains(header_code, "PassInput"), "pass_pipeline.h",
                   "PassView/PassManifest must not expose PassInput");
            expect(contains(header_code, "run(const PassView&"),
                   "pass_pipeline.h", "Pass::run takes const PassView&");
            expect(!contains(strip_comments_and_strings(p1_header),
                             "PassInput"),
                   "action_extract.h", "pass header must not use PassInput");
            expect(!contains(strip_comments_and_strings(a1_header),
                             "PassInput"),
                   "action_analysis.h", "pass header must not use PassInput");
            expect(!contains(strip_comments_and_strings(p1_source),
                             "PassInput"),
                   "action_extract.cpp", "pass source must not use PassInput");
            expect(!contains(strip_comments_and_strings(a1_source),
                             "PassInput"),
                   "action_analysis.cpp",
                   "pass source must not use PassInput");
        }
    }
}

void test_product_no_touch_and_fallback_shape() {
    const std::vector<std::string> product_files = {
        "src/codegen/function_codegen.cpp", "src/codegen/cfg_emitter.cpp",
        "src/codegen/cfg_emitter.h",        "src/codegen/out_writer.cpp",
        "src/codegen/out_builder.cpp",      "src/codegen/generation_validation.cpp",
        "src/codegen/validator.cpp",        "src/codegen/call_plan_resolver.cpp",
    };
    const std::vector<std::string> m1a_headers = {
        "action_ir.h",      "action_extract.h",   "action_analysis.h",
        "analysis_store.h", "pass_pipeline.h",    "barrier_ledger.h",
        "helper_catalog.h", "module_data_ir.h",   "m1a_observer.h",
        "pass_types.h",
    };
    for (const std::string& file : product_files) {
        std::string text;
        if (!read_text(file, &text)) {
            expect(false, file, "missing product source");
            continue;
        }
        const std::string comments = strip_comments(text);
        for (const std::string& header : m1a_headers) {
            expect(!include_line_has(comments, header), file,
                   "product file must not include M1a header " + header);
        }
    }
    // D15 marker is not added to LeafCodegenResult in M1a.
    std::string result_header;
    if (read_text("src/codegen/result.h", &result_header)) {
        expect(!contains(strip_comments_and_strings(result_header),
                         "KnownGapFallbackMarker"),
               "src/codegen/result.h",
               "M1a must not add KnownGapFallbackMarker to product result");
    } else {
        expect(false, "src/codegen/result.h", "missing result header");
    }
    // A1 manifest reads no helper catalog / plans / data (no P6/P7 hooks).
    std::string analysis_header;
    std::string analysis_source;
    if (read_text("src/codegen/action_analysis.h", &analysis_header) &&
        read_text("src/codegen/action_analysis.cpp", &analysis_source)) {
        const std::string a1 = strip_comments_and_strings(analysis_source);
        expect(!contains(a1, "view.helpers()") &&
                   !contains(a1, "view.plans()") &&
                   !contains(a1, "view.module()") &&
                   !contains(a1, "view.analyses()"),
               "src/codegen/action_analysis.cpp",
               "A1 reads only Machine/Action/Policy via declared accessors");
    }
}

void test_cmake_boundaries() {
    std::string cmake;
    if (!read_text("CMakeLists.txt", &cmake)) {
        expect(false, "CMakeLists.txt", "missing CMakeLists.txt");
        return;
    }
    const std::string pass_block =
        block_after(cmake, "add_library(age_engine_pass STATIC");
    expect(!pass_block.empty(), "CMakeLists.txt",
           "age_engine_pass target exists");
    for (const char* source :
         {"action_ir.cpp", "action_extract.cpp", "action_analysis.cpp",
          "analysis_store.cpp", "module_data_ir.cpp", "barrier_ledger.cpp",
          "helper_catalog.cpp", "pass_pipeline.cpp", "m1a_observer.cpp"}) {
        expect(pass_block.find(source) != std::string::npos, "CMakeLists.txt",
               std::string("age_engine_pass source ") + source);
    }
    const std::string gen_block =
        block_after(cmake, "add_library(age_engine_gen STATIC");
    for (const char* source :
         {"action_ir.cpp", "action_extract.cpp", "action_analysis.cpp",
          "analysis_store.cpp", "module_data_ir.cpp", "barrier_ledger.cpp",
          "helper_catalog.cpp", "pass_pipeline.cpp", "m1a_observer.cpp"}) {
        expect(gen_block.find(source) == std::string::npos, "CMakeLists.txt",
               std::string("age_engine_gen must not include ") + source);
    }
    const std::string product_block =
        block_after(cmake, "add_executable(age-engine");
    expect(product_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age-engine must not link age_engine_pass");
    expect(product_block.find("target_link_libraries(age-engine PRIVATE "
                              "age_engine_core)") != std::string::npos,
           "CMakeLists.txt", "age-engine links only age_engine_core");
    const std::string build_block =
        block_after(cmake, "add_library(age_engine_build STATIC");
    expect(build_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age_engine_build must not link age_engine_pass");
    expect(cmake.find("target_link_libraries(age_engine_03_coverage_probe "
                      "PRIVATE age_engine_gen age_engine_pass)") !=
               std::string::npos,
           "CMakeLists.txt", "coverage probe links age_engine_pass");
    const std::size_t coverage_real_gate =
        cmake.find("add_test(NAME age-engine-03-coverage-real");
    for (const char* test_name :
         {"age-engine-03-action-ir", "age-engine-03-pass-data",
          "age-engine-03-pass-ledger", "age-engine-03-fallback-policy",
          "age-engine-03-m1a-static"}) {
        const std::size_t position =
            cmake.find(std::string("add_test(NAME ") + test_name);
        expect(position != std::string::npos, "CMakeLists.txt",
               std::string("top-level test ") + test_name);
        expect(coverage_real_gate != std::string::npos &&
                   position < coverage_real_gate,
               "CMakeLists.txt",
               std::string("pure test must be before the asset-gated "
                           "coverage-real registration: ") +
                   test_name);
    }
}

}  // namespace

int main() {
    test_new_production_files();
    test_product_no_touch_and_fallback_shape();
    test_cmake_boundaries();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1a_static_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1a_static_probe: %d checks passed\n", g_checks);
    return 0;
}
