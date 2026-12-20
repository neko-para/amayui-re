// Module 03 M1b-1a (second half) static source/link-boundary probe.
//
// Read-only scan (comments/strings stripped): shared validator stays
// FunctionEntry/FunctionTable-free with one implementation and the old
// generate_function still calls each shared validator exactly once and keeps
// the old CfgEmitter path; P4/P3/P5 are test-only and do not read FunctionTable/
// resolver/raw bytes/emitter/out, never define a second manager/analyzer/
// generator/emitter/writer, and the P4/P3/P5 sources do not include product
// headers; CMake keeps product targets free of the pass library and keeps the
// new named tests top-level. Uses AGE_ENGINE_SOURCE_DIR; reads no asset.
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef AGE_ENGINE_SOURCE_DIR
#error "AGE_ENGINE_SOURCE_DIR must be defined for the M1b static probe"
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

std::size_t count_occurrences(const std::string& text,
                              const std::string& token) {
    std::size_t count = 0;
    for (std::size_t p = text.find(token); p != std::string::npos;
         p = text.find(token, p + token.size())) {
        ++count;
    }
    return count;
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

void expect_file_readable(const std::string& file, std::string* code) {
    std::string text;
    const bool ok = read_text(file, &text);
    expect(ok, file, "readable source");
    if (ok) {
        *code = strip_comments_and_strings(text);
    }
}

void test_shared_validator() {
    std::string header;
    std::string source;
    expect_file_readable("src/codegen/function_validation.h", &header);
    expect_file_readable("src/codegen/function_validation.cpp", &source);
    for (const std::string& token :
         {"FunctionEntry", "FunctionTable"}) {
        expect(!contains(header, token), "function_validation.h",
               "shared validator header must not reference " + token);
        expect(!contains(source, token), "function_validation.cpp",
               "shared validator source must not reference " + token);
    }
    // Unique definitions: each shared validator is defined exactly once, in
    // function_validation.cpp.
    for (const char* definition :
         {"bool validate_call_plans(", "bool validate_frame_plan(",
          "bool validate_eh_emit_plan(", "bool validate_emitter_support(",
          "bool map_validation_failure(",
          "bool frame_access_requires_plan(",
          "std::vector<EmitterSupportFailure> "
          "collect_emitter_support_failures("}) {
        expect(count_occurrences(source, definition) == 1,
               "function_validation.cpp",
               std::string("unique definition of ") + definition);
    }
    expect(contains(header, "collect_emitter_support_failures("),
           "function_validation.h",
           "additive support-failure enumeration API is declared");
    expect(contains(header, "EmitterSupportFailureKind"),
           "function_validation.h",
           "support-failure classification is declared");

    // Old generate_function: exactly one call to each shared validator, no
    // duplicate validator definition, and the old CfgEmitter path unchanged.
    std::string codegen;
    expect_file_readable("src/codegen/function_codegen.cpp", &codegen);
    for (const char* call :
         {"validate_call_plans(", "validate_frame_plan(",
          "validate_eh_emit_plan(", "validate_emitter_support(",
          "validate_generation_inputs(", "codegen_writes_from_facts("}) {
        expect(count_occurrences(codegen, call) == 1,
               "function_codegen.cpp",
               std::string("old generate_function calls once: ") + call);
    }
    for (const char* definition :
         {"bool validate_call_plans(", "bool validate_frame_plan(",
          "bool validate_eh_emit_plan(", "bool validate_emitter_support(",
          "bool map_validation_failure(",
          "collect_emitter_support_failures("}) {
        expect(!contains(codegen, definition), "function_codegen.cpp",
               std::string("no duplicate validator definition: ") + definition);
    }
    expect(contains(codegen, "CfgEmitter"), "function_codegen.cpp",
           "product still uses the single old CfgEmitter");
    expect(contains(codegen, "emitter.emit(out, &emit_error)"),
           "function_codegen.cpp",
           "old per-instruction emit call is unchanged in this half");
    for (const char* pass_token :
         {"P4CallResolutionPass", "P3PlanBindingPass",
          "P5EffectValidationPass", "P6HelperSelectionPass",
          "action_lowering_inputs.h", "action_call_resolution.h",
          "action_plan_binding.h", "action_effect_validation.h",
          "action_helper_selection.h", "ActionLoweringPlan",
          "p6_helper_selection_manifest"}) {
        expect(!contains(codegen, pass_token), "function_codegen.cpp",
               std::string("product does not reference M1b pass: ") +
                   pass_token);
    }
}

void test_candidate_pass_sources() {
    const std::vector<std::string> p4_files = {
        "src/codegen/action_call_resolution.h",
        "src/codegen/action_call_resolution.cpp",
    };
    const std::vector<std::string> p3_files = {
        "src/codegen/action_plan_binding.h",
        "src/codegen/action_plan_binding.cpp",
    };
    const std::vector<std::string> p5_files = {
        "src/codegen/action_effect_validation.h",
        "src/codegen/action_effect_validation.cpp",
    };
    const std::vector<std::string> p6_files = {
        "src/codegen/action_helper_selection.h",
        "src/codegen/action_helper_selection.cpp",
    };
    const std::vector<std::string> forbidden_headers = {
        "function_codegen.h",    "cfg_emitter.h",
        "out_model.h",           "out_builder.h",
        "out_writer.h",          "call_plan_resolver.h",
        "abi/function_table.h",
    };
    const std::vector<std::string> forbidden_tokens = {
        "resolve_call_plans(", "analyze_function(", "decode_instruction(",
        "build_cfg(",          "validate_instruction(",
        "generate_function(",  "CfgEmitter",        "out_writer",
        "out_builder",         "out::",             ".raw",
        "thread_local",        "FunctionTable",     "CfgFlagsPlan",
    };
    for (const std::string& file : p4_files) {
        std::string code;
        expect_file_readable(file, &code);
        for (const std::string& header : forbidden_headers) {
            expect(!contains(code, header), file,
                   "P4 must not include/reference " + header);
        }
        for (const std::string& token : forbidden_tokens) {
            expect(!contains(code, token), file,
                   "P4 forbidden token " + token);
        }
        expect(!contains(code, "FunctionEntry"), file,
               "P4 must not reference FunctionEntry");
        expect(!contains(code, "PassInput"), file,
               "P4 must not expose PassInput");
        for (const char* accessor :
             {"view.helpers()", "view.module()", "view.analyses()",
              "view.policy()", "view.terminal_set()",
              "view.lowering_binding()", "view.validation_inputs()"}) {
            expect(!contains(code, accessor), file,
                   std::string("P4 only reads machine/action/plans: ") +
                       accessor);
        }
    }
    for (const std::string& file : p3_files) {
        std::string code;
        expect_file_readable(file, &code);
        for (const std::string& header : forbidden_headers) {
            expect(!contains(code, header), file,
                   "P3 must not include/reference " + header);
        }
        for (const std::string& token : forbidden_tokens) {
            expect(!contains(code, token), file,
                   "P3 forbidden token " + token);
        }
        expect(!contains(code, "FunctionEntry"), file,
               "P3 must not reference FunctionEntry");
        expect(!contains(code, "PassInput"), file,
               "P3 must not expose PassInput");
        for (const char* accessor :
             {"view.helpers()", "view.module()", "view.analyses()",
              "view.policy()", "view.terminal_set()",
              "view.lowering_binding()", "view.validation_inputs()"}) {
            expect(!contains(code, accessor), file,
                   std::string("P3 only reads machine/action/plans: ") +
                       accessor);
        }
        for (const char* helper :
             {"HelperId", "Op::", "out::HelperId", "CfgEmitter"}) {
            expect(!contains(code, helper), file,
                   std::string("P3 does not select helper/op/emitter: ") +
                       helper);
        }
    }
    for (const std::string& file : p5_files) {
        std::string code;
        expect_file_readable(file, &code);
        for (const std::string& header :
             {"function_codegen.h", "cfg_emitter.h", "out_model.h",
              "out_builder.h", "out_writer.h", "call_plan_resolver.h",
              "abi/function_table.h"}) {
            expect(!contains(code, header), file,
                   "P5 must not include/reference " + header);
        }
        for (const std::string& token :
             {"FunctionTable", "resolve_call_plans(", "analyze_function(",
              "decode_instruction(", "build_cfg(", "validate_instruction(",
              "generate_function(", "CfgEmitter", "out_writer",
              "out_builder", "out::", ".raw", "thread_local",
              "CfgFlagsPlan", "PassInput"}) {
            expect(!contains(code, token), file,
                   "P5 forbidden token " + token);
        }
        for (const char* accessor :
             {"view.action()", "view.helpers()", "view.module()",
              "view.analyses()", "view.policy()", "view.lowering_binding()",
              "view.terminal_set()"}) {
            expect(!contains(code, accessor), file,
                   std::string("P5 only reads machine/plans/validation: ") +
                       accessor);
        }
        if (file == "src/codegen/action_effect_validation.cpp") {
            expect(count_occurrences(code, "validate_generation_inputs(") == 1,
                   file,
                   "P5 calls the single validate_generation_inputs once");
            expect(count_occurrences(code, "codegen_writes_from_facts(") == 1,
                   file,
                   "P5 uses the single codegen_writes_from_facts once");
        }
    }
    // M1b-1b P6 HelperSelection boundary: only the shared support predicate
    // (P-8 Machine read), Action/analysis/helper catalog/terminal/policy; no
    // FunctionEntry/FunctionTable/plan/resolver/emitter/out/thread_local, no
    // conservative liveness/Availability/flags-view read, no P7/ActionLowerer
    // implementation and no output.
    for (const std::string& file : p6_files) {
        std::string code;
        expect_file_readable(file, &code);
        for (const std::string& header : forbidden_headers) {
            expect(!contains(code, header), file,
                   "P6 must not include/reference " + header);
        }
        for (const std::string& token :
             {"resolve_call_plans(", "analyze_function(", "decode_instruction(",
              "build_cfg(", "validate_instruction(", "generate_function(",
              "CfgEmitter", "out_writer", "out_builder", "out::", ".raw",
              "thread_local", "FunctionTable", "FunctionEntry", "CfgFlagsPlan",
              "PassInput", "next_output"}) {
            expect(!contains(code, token), file,
                   "P6 forbidden token " + token);
        }
        for (const char* token :
             {"analysis.insns", "analysis.cfg", "machine->insns",
              "machine->cfg", "machine->facts", "machine->blocks",
              "ValidatedInsn", "InsnEffects", "Op::", "DecodedInsn",
              "ActionLoweringFlags", "ActionFlagsLiveness",
              "ActionAvailability", "P7CppLowering", "ActionLowerer"}) {
            expect(!contains(code, token), file,
                   std::string("P6 must not read/expose forbidden surface: ") +
                       token);
        }
        for (const char* accessor :
             {"view.plans()", "view.module()", "view.validation_inputs()",
              "view.lowering_binding()"}) {
            expect(!contains(code, accessor), file,
                   std::string("P6 only reads its declared accessors: ") +
                       accessor);
        }
    }
    // P6 reuses the single support predicate exactly once and never calls the
    // old bool/first-failure wrapper instead of collecting all failures.
    {
        std::string p6_source;
        expect_file_readable("src/codegen/action_helper_selection.cpp",
                             &p6_source);
        expect(count_occurrences(p6_source,
                                 "collect_emitter_support_failures(") == 1,
               "action_helper_selection.cpp",
               "P6 calls the single support predicate once");
        expect(!contains(p6_source, "bool validate_emitter_support("),
               "action_helper_selection.cpp",
               "P6 does not define a second support predicate");
        expect(!contains(p6_source, "validate_emitter_support("),
               "action_helper_selection.cpp",
               "P6 does not use the old first-failure wrapper as a second gate");
        expect(!contains(p6_source, "make_m1a_terminal_set("),
               "action_helper_selection.cpp",
               "P6 uses the M1b terminal set v2 only");
        expect(contains(p6_source, "make_m1b_terminal_set("),
               "action_helper_selection.cpp",
               "P6 manifest names the M1b terminal set v2");
        for (const char* token :
             {"PassKind::Lower", "DropReason::AbiStructuralAbsorbedIntoFramePlan"}) {
            expect(!contains(p6_source, token), "action_helper_selection.cpp",
                   std::string("P6 boundary token: ") + token);
        }
    }
    // The lowering value header exposes the P6/P7 interface (ActionLoweringPlan
    // ID=5 + decisions/support_failure/terminal+helper versions) without
    // pulling Machine/plan/validator/out-writer/emitter headers into P7.
    {
        std::string lowering_header;
        expect_file_readable("src/codegen/action_lowering.h", &lowering_header);
        for (const char* token :
             {"ActionLoweringPlan", "LoweringDecision", "LoweringKind",
              "support_failure", "terminal_set_version",
              "helper_catalog_version", "action_revision"}) {
            expect(contains(lowering_header, token), "action_lowering.h",
                   std::string("lowering header declares ") + token);
        }
        for (const char* forbidden :
             {"FunctionEntry", "FunctionTable", "cfg_emitter.h",
              "function_codegen.h", "call_plan_resolver.h", "out_model.h",
              "out_builder.h", "out_writer.h", "decode.h", "cfg.h",
              "action_analysis.h", "action_extract.h", "validator.h"}) {
            expect(!contains(lowering_header, forbidden),
                   "action_lowering.h",
                   std::string("lowering header must not include/reference ") +
                       forbidden);
        }
    }
    // P7/ActionLowerer is not implemented in this step: no candidate source
    // defines it and the product still uses the old CfgEmitter path.
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        for (const fs::directory_entry& entry :
             fs::directory_iterator(source_path("src/codegen"), ec)) {
            if (ec || !entry.is_regular_file() ||
                entry.path().extension() != ".cpp") {
                continue;
            }
            std::ifstream file(entry.path(), std::ios::binary);
            if (!file) {
                continue;
            }
            std::ostringstream stream;
            stream << file.rdbuf();
            const std::string code =
                strip_comments_and_strings(stream.str());
            for (const char* p7_token :
                 {"P7CppLoweringPass", "ActionLowerer"}) {
                expect(!contains(code, p7_token), entry.path().filename().string(),
                       std::string("no P7/ActionLowerer implementation: ") +
                           p7_token);
            }
        }
    }
    // No candidate pass defines a second manager/analyzer/generator/emitter/
    // writer or a second support/validation implementation.
    for (const std::string& file :
         {"src/codegen/action_call_resolution.cpp",
          "src/codegen/action_plan_binding.cpp",
          "src/codegen/action_effect_validation.cpp",
          "src/codegen/action_helper_selection.cpp",
          "src/codegen/action_lowering_inputs.cpp"}) {
        std::string code;
        expect_file_readable(file, &code);
        for (const char* token :
             {"PassManager::run(", "bool validate_call_plans(",
              "bool validate_emitter_support(",
              "bool validate_generation_inputs(",
              "analysis_value_type_matches(", "CfgEmitter"}) {
            expect(!contains(code, token), file,
                   std::string("no second manager/validator/emitter: ") +
                       token);
        }
    }
    // Exactly one PassManager::run definition remains (pass_pipeline.cpp).
    std::string pass_pipeline;
    expect_file_readable("src/codegen/pass_pipeline.cpp", &pass_pipeline);
    expect(count_occurrences(pass_pipeline, "PassManager::run(") == 1,
           "pass_pipeline.cpp", "single PassManager::run definition");

    // Repo-wide uniqueness over every src/codegen .cpp: the shared validators
    // and the manager have exactly one definition each (no second validator/
    // manager in another translation unit).
    namespace fs = std::filesystem;
    std::vector<std::string> codegen_sources;
    std::error_code ec;
    for (const fs::directory_entry& entry :
         fs::directory_iterator(source_path("src/codegen"), ec)) {
        if (!ec && entry.is_regular_file() &&
            entry.path().extension() == ".cpp") {
            codegen_sources.push_back(entry.path().string());
        }
    }
    std::sort(codegen_sources.begin(), codegen_sources.end());
    expect(!codegen_sources.empty(), "src/codegen",
           "enumerated .cpp sources for uniqueness scan");
    const std::vector<std::string> unique_definitions = {
        "bool validate_call_plans(", "bool validate_frame_plan(",
        "bool validate_eh_emit_plan(", "bool validate_emitter_support(",
        "bool map_validation_failure(",
        "bool frame_access_requires_plan(",
        "std::vector<EmitterSupportFailure> "
        "collect_emitter_support_failures(",
        "PassManager::run(",
    };
    std::vector<std::size_t> counts(unique_definitions.size(), 0);
    for (const std::string& path : codegen_sources) {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            continue;
        }
        std::ostringstream stream;
        stream << file.rdbuf();
        const std::string code = strip_comments_and_strings(stream.str());
        for (std::size_t i = 0; i < unique_definitions.size(); ++i) {
            counts[i] += count_occurrences(code, unique_definitions[i]);
        }
    }
    for (std::size_t i = 0; i < unique_definitions.size(); ++i) {
        expect(counts[i] == 1, "src/codegen",
               "unique definition across src/codegen: " +
                   unique_definitions[i]);
    }
}

void test_cmake_boundaries() {
    std::string cmake;
    const bool ok = read_text("CMakeLists.txt", &cmake);
    expect(ok, "CMakeLists.txt", "readable CMakeLists.txt");
    if (!ok) {
        return;
    }
    const std::string pass_block =
        block_after(cmake, "add_library(age_engine_pass STATIC");
    const std::string gen_block =
        block_after(cmake, "add_library(age_engine_gen STATIC");
    const std::string build_block =
        block_after(cmake, "add_library(age_engine_build STATIC");
    const std::string product_block =
        block_after(cmake, "add_executable(age-engine");
    const std::vector<std::string> pass_sources = {
        "action_lowering_inputs.cpp", "action_call_resolution.cpp",
        "action_plan_binding.cpp", "action_effect_validation.cpp",
        "action_helper_selection.cpp",
    };
    for (const std::string& source : pass_sources) {
        expect(pass_block.find(source) != std::string::npos,
               "CMakeLists.txt", "age_engine_pass source " + source);
        expect(gen_block.find(source) == std::string::npos,
               "CMakeLists.txt",
               "age_engine_gen must not include pass source " + source);
    }
    expect(build_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age_engine_build must not link age_engine_pass");
    expect(product_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age-engine must not link age_engine_pass");
    for (const char* test_name :
         {"age-engine-03-m1b-plan-call", "age-engine-03-m1b-static",
          "age-engine-03-m1b-lowering"}) {
        const std::size_t position =
            cmake.find(std::string("add_test(NAME ") + test_name);
        expect(position != std::string::npos, "CMakeLists.txt",
               std::string("named test registered: ") + test_name);
        const std::size_t gate =
            cmake.find("add_test(NAME age-engine-03-coverage-real");
        expect(position != std::string::npos && gate != std::string::npos &&
                   position < gate,
               "CMakeLists.txt",
               std::string("pure test before asset gate: ") + test_name);
    }
    // New P6 probe target links only the pass library and is not referenced by
    // the product/build libraries.
    const std::string lowering_block =
        block_after(cmake, "add_executable(age_engine_03_m1b_lowering_probe");
    expect(!lowering_block.empty(), "CMakeLists.txt",
           "age_engine_03_m1b_lowering_probe target exists");
    expect(lowering_block.find("age_engine_pass") != std::string::npos,
           "CMakeLists.txt",
           "m1b-lowering probe links the pass library");
    expect(lowering_block.find("age_engine_build") == std::string::npos,
           "CMakeLists.txt",
           "m1b-lowering probe must not link age_engine_build");
    expect(product_block.find("action_helper_selection") == std::string::npos,
           "CMakeLists.txt",
           "product target must not reference the P6 source");
}

}  // namespace

int main() {
    test_shared_validator();
    test_candidate_pass_sources();
    test_cmake_boundaries();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1b_static_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1b_static_probe: %d checks passed\n", g_checks);
    return 0;
}
