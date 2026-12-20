// Module 03 M1b-1a (second half) static source/link-boundary probe.
//
// Read-only scan (comments/strings stripped): M1b-2 final state.
// The unique action pipeline (P1/P4/P3/A1/P5/P6/P7 + flags plan) lives in
// age_engine_gen; the product generate_function runs that fixed order and no
// retired CfgEmitter/per-instruction path remains. Shared validators stay
// FunctionEntry/FunctionTable-free with one implementation; P3/P4/P6 keep the
// Machine-read whitelist; P7 keeps the accessor whitelist and helper decision
// consumption; age_engine_pass keeps only the test-only observer and depends on
// gen (never the reverse); product/build targets never link pass; named tests
// stay top-level. Uses AGE_ENGINE_SOURCE_DIR; reads no asset.
#include <algorithm>
#include <cctype>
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

bool has_node_id_minus_one(const std::string& code) {
    for (std::size_t pos = code.find(".value"); pos != std::string::npos;
         pos = code.find(".value", pos + 1)) {
        std::size_t p = pos + 6;
        while (p < code.size() &&
               (code[p] == ' ' || code[p] == '\t' || code[p] == '\n')) {
            ++p;
        }
        if (p >= code.size() || code[p] != '-') {
            continue;
        }
        ++p;
        while (p < code.size() &&
               (code[p] == ' ' || code[p] == '\t' || code[p] == '\n')) {
            ++p;
        }
        if (p >= code.size() || code[p] != '1') {
            continue;
        }
        std::size_t q = p + 1;
        if (q < code.size() && (code[q] == 'u' || code[q] == 'U')) {
            ++q;
        }
        if (q == code.size() ||
            !(std::isalnum(static_cast<unsigned char>(code[q])) ||
              code[q] == '_')) {
            return true;
        }
    }
    return false;
}

bool has_node_id_direct_subscript(const std::string& code) {
    for (std::size_t pos = code.find("nodes"); pos != std::string::npos;
         pos = code.find("nodes", pos + 1)) {
        std::size_t p = pos + 5;
        while (p < code.size() &&
               (code[p] == ' ' || code[p] == '\t' || code[p] == '\n')) {
            ++p;
        }
        if (p >= code.size() || code[p] != '[') {
            continue;
        }
        const std::size_t end = code.find(']', p + 1);
        if (end == std::string::npos) {
            continue;
        }
        const std::string inside = code.substr(p + 1, end - p - 1);
        if (inside.find("value") != std::string::npos ||
            inside.find("NodeId") != std::string::npos) {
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

std::string strip_cmake_comments(const std::string& text) {
    std::string out;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) {
            line.resize(hash);
        }
        out += line;
        out += '\n';
    }
    return out;
}

void expect_file_readable(const std::string& file, std::string* code) {
    std::string text;
    const bool ok = read_text(file, &text);
    expect(ok, file, "readable source");
    if (ok) {
        *code = strip_comments_and_strings(text);
    }
}

std::vector<std::string> quoted_includes(const std::string& text) {
    std::vector<std::string> includes;
    const std::string marker = "#include \"";
    for (std::size_t p = text.find(marker); p != std::string::npos;
         p = text.find(marker, p + marker.size())) {
        const std::size_t start = p + marker.size();
        const std::size_t end = text.find('"', start);
        if (end != std::string::npos) {
            includes.push_back(text.substr(start, end - start));
        }
    }
    return includes;
}

bool include_line_has(const std::string& text, const std::string& needle) {
    for (const std::string& include : quoted_includes(text)) {
        if (include.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string function_slice(const std::string& text, const std::string& begin) {
    const std::size_t start = text.find(begin);
    if (start == std::string::npos) {
        return {};
    }
    const std::size_t end = text.find("\n}", start + begin.size());
    if (end == std::string::npos) {
        return {};
    }
    return text.substr(start, end - start + 2);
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

    // M1b-2 product entry: generate_function is the single action-pipeline
    // driver. It must not call/define the shared validators directly or retain
    // any retired per-instruction emitter/flags/candidate path; it runs the
    // fixed pass order and the single writer.
    std::string codegen;
    expect_file_readable("src/codegen/function_codegen.cpp", &codegen);
    for (const char* call :
         {"validate_call_plans(", "validate_frame_plan(",
          "validate_eh_emit_plan(", "validate_emitter_support(",
          "validate_generation_inputs(", "codegen_writes_from_facts(",
          "analyze_cfg_flags", "CfgEmitter", "emit_insn(", "lower_via_action",
          "map_emit_error("}) {
        expect(!contains(codegen, call), "function_codegen.cpp",
               std::string("product entry no longer calls retired/direct path: ") +
                   call);
    }
    for (const char* definition :
         {"bool validate_call_plans(", "bool validate_frame_plan(",
          "bool validate_eh_emit_plan(", "bool validate_emitter_support(",
          "bool map_validation_failure(",
          "collect_emitter_support_failures("}) {
        expect(!contains(codegen, definition), "function_codegen.cpp",
               std::string("no duplicate validator definition: ") + definition);
    }
    expect(contains(codegen, "check_generation_entry("),
           "function_codegen.cpp",
           "product entry uses the shared entry checks");
    expect(contains(codegen, "merge_generation_validation("),
           "function_codegen.cpp",
           "product entry uses the shared validation merge");
    expect(!contains(codegen, "action_generate_candidate"),
           "function_codegen.cpp",
           "candidate driver is deleted");
    const std::vector<std::string> pass_order = {
        "P1MachineToActionPass", "P4CallResolutionPass", "P3PlanBindingPass",
        "A1ActionAnalysesPass", "P5EffectValidationPass",
        "P6HelperSelectionPass", "P7CppLoweringPass"};
    std::size_t previous = 0;
    bool saw_all = true;
    for (const std::string& pass : pass_order) {
        const std::size_t position = codegen.find(pass);
        if (position == std::string::npos || position < previous) {
            saw_all = false;
        } else {
            previous = position;
        }
    }
    expect(saw_all, "function_codegen.cpp",
           "product entry adds P1->P4->P3->A1->P5->P6->P7 in order (M2)");
    expect(count_occurrences(codegen, "PassManager manager(") == 1,
           "function_codegen.cpp", "one per-call PassManager");
    expect(count_occurrences(codegen, "write_function(") == 1,
           "function_codegen.cpp", "one out::writer call");
    expect(count_occurrences(codegen, "bool generate_function(") == 1,
           "function_codegen.cpp", "one generate_function definition");
    std::string entry_header;
    std::string entry_source;
    expect_file_readable("src/codegen/generation_entry.h", &entry_header);
    expect_file_readable("src/codegen/generation_entry.cpp", &entry_source);
    for (const char* token :
         {"check_generation_entry(", "merge_generation_validation("}) {
        expect(contains(entry_header, token) &&
                   contains(entry_source, token),
               "generation_entry",
               std::string("shared entry check declared/defined: ") + token);
    }
    for (const char* token :
         {"CfgEmitter", "PassManager", "ActionLowerer", "function_codegen.h",
          "out_writer", "out::", ".raw", "thread_local", "FunctionTable",
          "action_ir.h", "action_lowering.h", "pass_pipeline.h",
          "action_extract.h", "action_analysis.h"}) {
        expect(!contains(entry_header, token) && !contains(entry_source, token),
               "generation_entry",
               std::string("shared entry unit forbidden token: ") + token);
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
              "view.policy()", "view.lowering_binding()",
              "view.terminal_set()"}) {
            expect(!contains(code, accessor), file,
                   std::string("P5 only reads machine/plans/validation/"
                               "analyses: ") +
                       accessor);
        }
        if (file == "src/codegen/action_effect_validation.cpp") {
            expect(contains(code, "view.analyses()"), file,
                   "P5 reads A1 ActionAvailability through view.analyses() "
                   "(M2)");
        }
        for (const char* exposure :
             {"register_parameter_regs", "this_at_index0_ecx", "this_unused",
              "has_stack_params", "stack_param_count", "frame_unknown",
              "stack_base_model", "caller_abi.frame"}) {
            expect(!contains(code, exposure), file,
                   std::string("P5 must not read exposure-only field: ") +
                       exposure);
        }
        if (file == "src/codegen/action_effect_validation.cpp") {
            expect(count_occurrences(code, "validate_generation_inputs(") == 1,
                   file,
                   "P5 calls the single validate_generation_inputs once");
            expect(count_occurrences(code, "codegen_writes_from_facts(") == 1,
                   file,
                   "P5 uses the single codegen_writes_from_facts once");
            expect(contains(code, "AnalysisId::ActionAvailability"), file,
                   "P5 declares/reads A1 ActionAvailability (M2)");
            expect(!contains(code, "InputKind::Policy"), file,
                   "P5 manifest/stamp must not name Policy (M-7)");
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
        "bool generate_function(",
        "bool write_function(",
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

void test_m2_policy_sources() {
    // M2 (D-M2-4/M-6): the shared validation has no call-plan input/step 4;
    // the failure kind is still declared and mapped in the shared mapper, and
    // only P5 constructs it. The missing-entry allowance predicate is exported
    // under its real name and shared by validate + P5.
    {
        std::string header;
        std::string source;
        expect_file_readable("src/codegen/generation_validation.h", &header);
        expect_file_readable("src/codegen/generation_validation.cpp", &source);
        const std::string h = strip_comments_and_strings(header);
        const std::string c = strip_comments_and_strings(source);
        expect(!contains(h, "CallEmitPlan") && !contains(h, "CallArgSource") &&
                   !contains(h, ".calls"),
               "generation_validation.h",
               "no call-plan validation input/step 4 remains (M2)");
        expect(contains(h, "bool gpr_missing_allowed("),
               "generation_validation.h",
               "shared gpr_missing_allowed predicate is declared");
        expect(contains(c, "bool gpr_missing_allowed("),
               "generation_validation.cpp",
               "shared gpr_missing_allowed predicate is defined");
        expect(!contains(c, "CallEmitPlan") && !contains(c, "CallArgSource"),
               "generation_validation.cpp",
               "no call-plan Reg-argument loop remains (M2)");
        expect(count_occurrences(c, "CallArgReadBeforeWrite") == 1 &&
                   contains(c, "case GenerationValidationFailureKind::"
                               "CallArgReadBeforeWrite:"),
               "generation_validation.cpp",
               "only the shared mapper case retains CallArgReadBeforeWrite");
        expect(!contains(c, "plan.args") && !contains(c, "inputs.calls"),
               "generation_validation.cpp",
               "validate_generation_inputs has no step 4");
        expect(contains(h, "validate_generation_inputs(") &&
                   count_occurrences(c, "bool validate_generation_inputs(") == 1,
               "generation_validation",
               "single validate_generation_inputs definition");
    }
    {
        std::string source;
        expect_file_readable("src/codegen/action_effect_validation.cpp",
                             &source);
        const std::string c = strip_comments_and_strings(source);
        expect(count_occurrences(c, "CallArgReadBeforeWrite") == 1 &&
                   contains(c, "GenerationValidationFailureKind::"
                               "CallArgReadBeforeWrite"),
               "action_effect_validation.cpp",
               "P5 is the only constructor of the F2a call-arg failure");
        expect(count_occurrences(c, "gpr_missing_allowed(") == 1,
               "action_effect_validation.cpp",
               "P5 uses the shared gpr_missing_allowed predicate once");
        expect(contains(c, "validate_generation_inputs(") &&
                   count_occurrences(c, "validate_generation_inputs(") == 1,
               "action_effect_validation.cpp",
               "P5 validates with the single shared validator once");
        expect(contains(c, "node_for_source(") &&
                   contains(c, "fact_index.has_value()"),
               "action_effect_validation.cpp",
               "P5 fails closed on the availability source/fact lookup");
        expect(contains(c, "index < 8"),
               "action_effect_validation.cpp",
               "P5 keeps the index < 8 gpr array guard (H-2)");
        for (const char* forbidden :
             {"AbiCall", "FunctionTable", "resolve_call_plans(",
              "select_ecx_role_from_facts", "infer_generic_abi_from_facts",
              "infer_guest_abi", "check_caller_abi",
              "merge_generation_validation"}) {
            expect(!contains(c, forbidden), "action_effect_validation.cpp",
                   std::string("P5 forbidden token: ") + forbidden);
        }
        expect(!source.empty() &&
                   source.find("abi/abi_inference.h") == std::string::npos &&
                   source.find("build/product_function_binding.h") ==
                       std::string::npos,
               "action_effect_validation.cpp",
               "P5 includes no 02 ABI inference/policy header");
    }
    // P4 (M2 unchanged ownership): no 02 ABI selector/inference/merge or
    // FunctionTable/resolver use in the pass or its headers.
    for (const char* path : {"src/codegen/action_call_resolution.h",
                             "src/codegen/action_call_resolution.cpp"}) {
        std::string text;
        expect_file_readable(path, &text);
        const std::string c = strip_comments_and_strings(text);
        for (const char* forbidden :
             {"select_ecx_role_from_facts", "infer_generic_abi_from_facts",
              "infer_guest_abi", "check_caller_abi",
              "merge_generation_validation", "FunctionTable",
              "resolve_call_plans"}) {
            expect(!contains(c, forbidden), path,
                   std::string("P4 forbidden M2 token: ") + forbidden);
        }
        expect(text.find("abi/abi_inference.h") == std::string::npos &&
                   text.find("build/product_function_binding.h") ==
                       std::string::npos,
               path, "P4 includes no 02 ABI inference/policy header");
    }
    // M2 (D-M2-3): only A1's ValidationInputs requirement is optional.
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::size_t optional_assignments = 0;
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
            const std::string c =
                strip_comments_and_strings(stream.str());
            const std::size_t count =
                count_occurrences(c, ".optional = true");
            if (count != 0) {
                expect(entry.path().filename().string() ==
                               "action_analysis.cpp" &&
                           count == 1,
                       entry.path().string(),
                       "only A1's ValidationInputs requirement is optional");
                optional_assignments += count;
            }
        }
        expect(optional_assignments == 1, "src/codegen",
               "exactly one optional requirement assignment (A1)");
    }
    // A1 (M2): optional ValidationInputs, caller-ABI copy only, no ABI
    // selector/inference/merge, no plan/EH/frame types from the transitive
    // action_lowering_inputs.h include (L-3), and no AbiCall consumption in
    // compute_action_availability.
    {
        std::string header;
        std::string source;
        expect_file_readable("src/codegen/action_analysis.h", &header);
        expect_file_readable("src/codegen/action_analysis.cpp", &source);
        const std::string h = strip_comments_and_strings(header);
        const std::string c = strip_comments_and_strings(source);
        expect(contains(c, "view.validation_inputs()"),
               "action_analysis.cpp",
               "A1 reads the optional ValidationInputs accessor");
        expect(contains(c, "validation_requirement.optional = true"),
               "action_analysis.cpp",
               "A1 ValidationInputs requirement is optional");
        for (const char* forbidden :
             {"select_ecx_role_from_facts", "infer_generic_abi_from_facts",
              "infer_guest_abi", "check_caller_abi",
              "merge_generation_validation", "FunctionTable",
              "resolve_call_plans", "CallEmitPlan", "PlanBundle", "FramePlan",
              "EhEmitPlan", "FunctionLoweringBinding", ".params", "GuestAbi"}) {
            expect(!contains(c, forbidden) && !contains(h, forbidden),
                   "action_analysis",
                   std::string("A1 forbidden token: ") + forbidden);
        }
        expect(source.find("abi/abi_inference.h") == std::string::npos &&
                   source.find("build/product_function_binding.h") ==
                       std::string::npos,
               "action_analysis.cpp",
               "A1 includes no 02 ABI inference/policy header");
        expect(contains(c, "node.sources"),
               "action_analysis.cpp",
               "availability nodes retain all source refs");
        expect(contains(c, "node_for_source("),
               "action_analysis.cpp",
               "availability source-EA lookup is implemented");
        expect(contains(c, "validation->validation.allowed_entry_live_in"),
               "action_analysis.cpp",
               "A1 copies the already-merged allowed entry live-in");
        expect(contains(c, "entry.abi.id") && !contains(c, "entry.abi.params"),
               "action_analysis.cpp",
               "A1 copies ABI identity only, never scans GuestAbi.params");
        // Function slice of the 4-argument compute implementation: it projects
        // node sources/facts and never reads AbiCall payload/kind.
        const std::string marker =
            "const FunctionValidationInputs* validation) {";
        const std::size_t start = c.find(marker);
        const std::size_t end =
            start == std::string::npos
                ? std::string::npos
                : c.find("\n}", start + marker.size());
        expect(start != std::string::npos && end != std::string::npos,
               "action_analysis.cpp",
               "compute_action_availability M2 implementation slice found");
        if (start != std::string::npos && end != std::string::npos) {
            const std::string slice = c.substr(start, end - start + 2);
            for (const char* forbidden :
                 {"AbiCall", "AbiCallPayload", "AbiCallArg", "target_ea",
                  "host_symbol", "payload"}) {
                expect(!contains(slice, forbidden), "action_analysis.cpp",
                       std::string("action availability must not consume "
                                   "AbiCall: ") +
                           forbidden);
            }
        }
    }
    // H-1: the store accepts Function-unit CallerAbi stamps and the pipeline
    // feeds CallerAbi from validation inputs only.
    {
        std::string store;
        std::string pipeline;
        expect_file_readable("src/codegen/analysis_store.cpp", &store);
        expect_file_readable("src/codegen/pass_pipeline.cpp", &pipeline);
        const std::string sc = strip_comments_and_strings(store);
        const std::string pc = strip_comments_and_strings(pipeline);
        expect(contains(sc, "case InputKind::CallerAbi:") &&
                   contains(sc, "dep.unit.kind == UnitKind::Function"),
               "analysis_store.cpp",
               "CallerAbi dependency shape is Function-unit only (H-1)");
        expect(contains(pc, "InputKind::CallerAbi") &&
                   contains(pc, "state.validation->revision"),
               "pass_pipeline.cpp",
               "CallerAbi stamp dependency comes from validation revision");
        expect(contains(pc, "case InputKind::CallerAbi:"),
               "pass_pipeline.cpp",
               "requirement_satisfied has a CallerAbi branch (H-1)");
    }
    // Driver (M-4): the exposure observation is filled once from the attached
    // ABI with the shared parameter helper; product revision stays 0.
    {
        std::string codegen;
        expect_file_readable("src/codegen/function_codegen.cpp", &codegen);
        const std::string c = strip_comments_and_strings(codegen);
        expect(contains(c, "CallerAbiObservation") &&
                   contains(c, "abi_register_parameter_regs("),
               "function_codegen.cpp",
               "driver fills the CallerAbiObservation with the shared helper");
        expect(!contains(c, "validation->revision"),
               "function_codegen.cpp",
               "product FunctionValidationInputs revision stays 0 (M-3)");
        std::string entry_header;
        std::string entry_source;
        expect_file_readable("src/codegen/generation_entry.h", &entry_header);
        expect_file_readable("src/codegen/generation_entry.cpp", &entry_source);
        expect(contains(strip_comments_and_strings(entry_header),
                        "abi_register_parameter_regs(") &&
                   contains(strip_comments_and_strings(entry_source),
                            "abi::RegSet abi_register_parameter_regs("),
               "generation_entry",
               "single exported ABI parameter interpretation helper");
    }
}

void test_p7_lowering_sources() {
    // Pure ActionLowerer source/header boundary.
    std::string lowering_header;
    std::string lowering_source;
    expect(read_text("src/codegen/action_lowering.h", &lowering_header),
           "action_lowering.h", "readable P7 header");
    expect(read_text("src/codegen/action_lowering.cpp", &lowering_source),
           "action_lowering.cpp", "readable ActionLowerer source");
    {
        const std::string code = strip_comments_and_strings(lowering_header);
        for (const char* token :
             {"ActionLowerer", "LoweringError", "LoweringErrorKind",
              "FunctionLoweringBinding", "ActionLoweringPlan",
              "ActionLoweringFlags", "kUnsupportedDecision",
              "kRetImmMismatch", "kStackArgUnmapped", "kCallPlanMissing",
              "kMovSourceUnsupported", "kReturnKindUnsupported",
              "kCallReturnRegisterMissing", "kCalleeSavedSaveUnsupported",
              "kCalleeSavedRestoreUnsupported", "kOperandNotValueSource",
              "kJccConditionUnsupported", "kStructuralUnsupported",
              "kRoleUnsupported", "kUnknownOp", "kMovzxShape",
              "kInternalWriterFailure"}) {
            expect(contains(code, token), "action_lowering.h",
                   std::string("P7 header declares ") + token);
        }
        // L-4: direct self-contained includes; no out/validator/emitter closure.
        const std::vector<std::string> header_includes =
            quoted_includes(lowering_header);
        for (const char* include : {"codegen/action_ir.h",
                                    "codegen/pass_types.h",
                                    "codegen/helper_catalog.h",
                                    "abi/abi_lowering.h"}) {
            expect(std::find(header_includes.begin(), header_includes.end(),
                             include) != header_includes.end(),
                   "action_lowering.h",
                   std::string("P7 header directly includes ") + include);
        }
        for (const char* token :
             {"FunctionEntry", "FunctionTable", "cfg_emitter.h",
              "function_codegen.h", "call_plan_resolver.h", "out_model.h",
              "out_builder.h", "out_writer.h", "decode.h", "cfg.h",
              "action_analysis.h", "action_extract.h", "validator.h",
              "GuestAbi", "resolve_call_plans", "Op::"}) {
            expect(!contains(code, token), "action_lowering.h",
                   std::string("P7 header must not reference ") + token);
        }
    }
    {
        std::string text;
        expect(read_text("src/codegen/action_lowering.cpp", &text),
               "action_lowering.cpp", "readable ActionLowerer source");
        const std::string code = strip_comments_and_strings(text);
        const std::vector<std::string> includes = quoted_includes(text);
        const std::vector<std::string> allowed = {
            "codegen/action_lowering.h", "codegen/action_lowering_flags.h",
            "codegen/out_builder.h", "codegen/out_model.h"};
        for (const std::string& include : includes) {
            expect(std::find(allowed.begin(), allowed.end(), include) !=
                       allowed.end(),
                   "action_lowering.cpp",
                   "allowed direct include: " + include);
        }
        for (const std::string& include : includes) {
            for (const char* token :
                 {"validator.h", "cfg.h", "cfg_emitter.h", "decode.h",
                  "call_plan_resolver.h", "abi/function_table.h",
                  "eh/eh_emit_plan.h", "threads/frame_plan.h",
                  "action_analysis.h", "action_extract.h",
                  "function_codegen.h", "out_writer.h",
                  "action_lowering_binding.h", "helper_catalog.h",
                  "pass_pipeline.h"}) {
                expect(include.find(token) == std::string::npos,
                       "action_lowering.cpp",
                       std::string("forbidden direct include ") + token);
            }
        }
        // out::BinaryOp::/UnaryOp:: are output-model ops, not decoded Op
        // dispatch: scrub those two spellings before the old `Op::` check.
        std::string scrubbed = code;
        for (const char* allowed_op :
             {"out::BinaryOp::", "out::UnaryOp::", "BinaryOp::",
              "UnaryOp::"}) {
            const std::string token = allowed_op;
            for (std::size_t p = scrubbed.find(token); p != std::string::npos;
                 p = scrubbed.find(token, p + token.size())) {
                scrubbed.replace(p, token.size(), "OUTPUT_OP");
            }
        }
        for (const char* token :
             {"ActionFlagsLiveness", "ActionAvailability", "ActionEffectFacts",
              "Cfg", "DecodedInsn", "Op::", "CfgEmitter", "CallEmitPlan",
              "FunctionAnalysis", "FunctionEntry", "GuestAbi",
              "resolve_call_plans", "validate_emitter_support",
              "analyze_function(", "decode_instruction(", "build_cfg(",
              ".raw", "thread_local", "MemoryKind", "PassView", "view."}) {
            expect(!contains(scrubbed, token), "action_lowering.cpp",
                   std::string("ActionLowerer forbidden token ") + token);
        }
        for (const char* pattern :
             {"static std::unordered_map", "static std::map",
              "static std::vector", "static std::set",
              "static std::unordered_set"}) {
            expect(!contains(code, pattern), "action_lowering.cpp",
                   std::string("static container pattern ") + pattern);
        }
        expect(!contains(code, "0x48E") && !contains(code, "0x4BA"),
               "action_lowering.cpp", "no real root EA literals");
        expect(!contains(code, "analyze_cfg_flags") &&
                   !contains(code, "emit_insn(") &&
                   !contains(code, "write_function("),
               "action_lowering.cpp",
               "P7 lowerer does not call the old flags/emitter/writer");
        // M13: the only HelperId:: tokens are the 1:1 mapping function; the
        // helper id comes from decision.helper, never from MemoryKind/width.
        const std::string helper_slice = function_slice(
            code, "out::HelperId to_out_helper(HelperId id)");
        expect(!helper_slice.empty(), "action_lowering.cpp",
               "single decision->out helper mapping function exists");
        for (const char* helper_token :
             {"HelperId::MemRd32", "HelperId::MemRd8", "HelperId::MemWr32"}) {
            expect(count_occurrences(code, helper_token) ==
                       count_occurrences(helper_slice, helper_token),
                   "action_lowering.cpp",
                   std::string("helper id token only in 1:1 mapping: ") +
                       helper_token);
        }
        expect(contains(code, "decision.helper"), "action_lowering.cpp",
               "P7 consumes decision.helper");
        expect(!contains(code, "MemoryKind"), "action_lowering.cpp",
               "P7 never selects a helper by MemoryKind/width");
        // L-4/L-5: direct lowerer callers cannot lower a plan carrying a
        // support failure or an illegal helper, and a reused LoweringError
        // does not leak a stale mnemonic.
        expect(contains(code, "plan_.support_failure.has_value()"),
               "action_lowering.cpp",
               "lowerer rejects a plan carrying support_failure");
        expect(contains(code, "terminal_.is_legal_helper("),
               "action_lowering.cpp",
               "lowerer checks helper legality for direct callers");
        expect(count_occurrences(code, "error_->mnemonic.reset()") >= 2,
               "action_lowering.cpp",
               "lowerer clears the stale mnemonic on failure");
    }
    // M12 binding builder is a separate driver data TU; it is the only P7-side
    // file that reads GuestAbi, and it is not included by the lowerer.
    {
        std::string binding_header;
        std::string binding_source;
        expect(read_text("src/codegen/action_lowering_binding.h",
                         &binding_header),
               "action_lowering_binding.h", "readable binding builder header");
        expect(read_text("src/codegen/action_lowering_binding.cpp",
                         &binding_source),
               "action_lowering_binding.cpp",
               "readable binding builder source");
        const std::string header_code =
            strip_comments_and_strings(binding_header);
        const std::string code = strip_comments_and_strings(binding_source);
        for (const char* token :
             {"fill_function_lowering_binding", "GuestAbi", "HostSignature"}) {
            expect(contains(header_code, token), "action_lowering_binding.h",
                   std::string("binding builder header declares ") + token);
        }
        for (const char* token :
             {"guest_abi", "host_signature", "param_var_for_guest"}) {
            expect(contains(code, token), "action_lowering_binding.cpp",
                   std::string("binding builder uses ") + token);
        }
        for (const char* token :
             {"CfgEmitter", "emit_insn(", "analyze_function(",
              "decode_instruction(", "generate_function(", "FunctionTable",
              "FunctionEntry", "ActionFlagsLiveness", "thread_local",
              "out_writer", "resolve_call_plans("}) {
            expect(!contains(code, token), "action_lowering_binding.cpp",
                   std::string("binding builder forbidden token ") + token);
        }
    }
    // P7 pass adapter: thin, whitelisted accessors only, versions() metadata
    // stamps, no Machine content/old emitter/writer/helper re-selection.
    {
        std::string pass_header;
        std::string pass_source;
        expect(read_text("src/codegen/action_cpp_lowering.h", &pass_header),
               "action_cpp_lowering.h", "readable P7 pass header");
        expect(read_text("src/codegen/action_cpp_lowering.cpp", &pass_source),
               "action_cpp_lowering.cpp", "readable P7 pass source");
        const std::string header_code =
            strip_comments_and_strings(pass_header);
        const std::string code = strip_comments_and_strings(pass_source);
        for (const char* token :
             {"P7CppLoweringPass", "p7_cpp_lowering_manifest",
              "lowering_error_to_pass_diagnostic"}) {
            expect(contains(header_code, token), "action_cpp_lowering.h",
                   std::string("P7 pass header declares ") + token);
        }
        for (const char* include :
             {"cfg_emitter.h", "function_codegen.h", "call_plan_resolver.h",
              "abi/function_table.h", "action_analysis.h", "action_extract.h",
              "cfg.h", "decode.h", "out_writer.h", "validator.h",
              "action_lowering_binding.h", "eh/eh_emit_plan.h",
              "threads/frame_plan.h"}) {
            expect(!contains(pass_source, include), "action_cpp_lowering.cpp",
                   std::string("P7 pass must not include/reference ") + include);
        }
        for (const char* accessor :
             {"view.versions()", "view.analyses()", "view.action()",
              "view.lowering_binding()", "view.terminal_set()",
              "view.policy()"}) {
            expect(contains(code, accessor), "action_cpp_lowering.cpp",
                   std::string("P7 pass uses allowed accessor ") + accessor);
        }
        for (const char* accessor :
             {"view.machine()", "view.plans()", "view.module()",
              "view.validation_inputs()", "view.helpers()"}) {
            expect(!contains(code, accessor), "action_cpp_lowering.cpp",
                   std::string("P7 pass must not use accessor ") + accessor);
        }
        for (const char* token :
             {"IrKind::Machine", "FunctionEntry", "FunctionTable",
              "CfgEmitter", "out_writer", "out_builder", "emit_insn(",
              "analyze_cfg_flags", "CfgFlagsPlan", "CallEmitPlan",
              "DecodedInsn", "Op::", "ActionFlagsLiveness",
              "ActionAvailability", "ActionEffectFacts", "analysis.insns",
              "analysis.cfg", "machine->", "ValidatedInsn", "InsnEffects",
              "resolve_call_plans(", "analyze_function(", "decode_instruction(",
              "build_cfg(", ".raw", "thread_local"}) {
            expect(!contains(code, token), "action_cpp_lowering.cpp",
                   std::string("P7 pass forbidden token ") + token);
        }
        for (const char* pattern :
             {"static std::unordered_map", "static std::map",
              "static std::vector", "static std::set",
              "static std::unordered_set"}) {
            expect(!contains(code, pattern), "action_cpp_lowering.cpp",
                   std::string("static container pattern ") + pattern);
        }
        for (const char* stamp :
             {"make_cache_stamp(view.versions(),",
              "InputKind::Action, InputKind::Machine",
              "InputKind::HelperCatalog, InputKind::Policy",
              "InputKind::Machine, InputKind::Policy"}) {
            expect(contains(code, stamp), "action_cpp_lowering.cpp",
                   std::string("P7 expected stamp uses ") + stamp);
        }
        expect(contains(code, "PassKind::Lower"), "action_cpp_lowering.cpp",
               "P7 manifest is PassKind::Lower");
        expect(contains(code, "lowerer.lower("), "action_cpp_lowering.cpp",
               "P7 pass calls the single ActionLowerer");
        expect(count_occurrences(code, "lowerer.lower(") == 1,
               "action_cpp_lowering.cpp",
               "P7 pass calls the lowerer exactly once");
    }
    // Unique P7 definitions across src/codegen (no second lowerer/pass/builder).
    {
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
        const std::vector<std::string> unique = {
            "bool ActionLowerer::lower(",
            "PassResult P7CppLoweringPass::run(",
            "PassManifest p7_cpp_lowering_manifest(",
            "bool fill_function_lowering_binding(",
        };
        std::vector<std::size_t> counts(unique.size(), 0);
        for (const std::string& path : codegen_sources) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                continue;
            }
            std::ostringstream stream;
            stream << file.rdbuf();
            const std::string code =
                strip_comments_and_strings(stream.str());
            for (std::size_t i = 0; i < unique.size(); ++i) {
                counts[i] += count_occurrences(code, unique[i]);
            }
        }
        for (std::size_t i = 0; i < unique.size(); ++i) {
            expect(counts[i] == 1, "src/codegen",
                   "unique definition across src/codegen: " + unique[i]);
        }
    }
}

void test_product_driver_source() {
    std::string header;
    std::string source;
    expect(read_text("src/codegen/function_codegen.h", &header),
           "function_codegen.h", "readable product entry header");
    expect_file_readable("src/codegen/function_codegen.cpp", &source);
    expect(contains(header, "struct GenerateInputs"), "function_codegen.h",
           "public GenerateInputs contract is kept");
    expect(contains(header, "bool generate_function(const abi::FunctionEntry"),
           "function_codegen.h", "public generate_function signature is kept");
    expect(contains(source, "bool generate_function("),
           "function_codegen.cpp", "product generate_function definition");
    // M1b-2 deleted the test-only candidate and the old per-instruction
    // emitter; no source may retain them.
    expect(!contains(source, "ActionLowerer"), "function_codegen.cpp",
           "product entry does not bypass the P7 pass");
    expect(!contains(source, "action_generate_candidate"),
           "function_codegen.cpp", "candidate driver is deleted");
    for (const char* retired :
         {"src/codegen/action_generate_candidate.h",
          "src/codegen/action_generate_candidate.cpp",
          "src/codegen/cfg_emitter.h", "src/codegen/cfg_emitter.cpp"}) {
        std::ifstream file(source_path(retired), std::ios::binary);
        expect(!static_cast<bool>(file), retired,
               "retired source/header is deleted");
    }
    // Repo-wide uniqueness/absence scan over src/codegen sources + headers.
    {
        namespace fs = std::filesystem;
        std::vector<std::string> codegen_files;
        std::error_code ec;
        for (const fs::directory_entry& entry :
             fs::directory_iterator(source_path("src/codegen"), ec)) {
            if (!ec && entry.is_regular_file() &&
                (entry.path().extension() == ".cpp" ||
                 entry.path().extension() == ".h")) {
                codegen_files.push_back(entry.path().string());
            }
        }
        std::sort(codegen_files.begin(), codegen_files.end());
        expect(!codegen_files.empty(), "src/codegen",
               "enumerated codegen sources for absence scan");
        std::size_t generate_defs = 0;
        std::size_t flags_plan_defs = 0;
        std::size_t flags_plan_calls = 0;
        std::size_t old_emitter_symbols = 0;
        std::size_t lower_via_action_symbols = 0;
        for (const std::string& path : codegen_files) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                continue;
            }
            std::ostringstream stream;
            stream << file.rdbuf();
            const std::string code =
                strip_comments_and_strings(stream.str());
            const bool is_cpp =
                path.size() >= 4 &&
                path.compare(path.size() - 4, 4, ".cpp") == 0;
            if (is_cpp) {
                generate_defs +=
                    count_occurrences(code, "bool generate_function(");
                flags_plan_defs +=
                    count_occurrences(code, "CfgFlagsPlan analyze_cfg_flags(");
                flags_plan_calls +=
                    count_occurrences(code, "analyze_cfg_flags(");
            }
            for (const char* token :
                 {"CfgEmitter", "CfgEmitError", "CfgEmitterConfig",
                  "CfgLocalSlot"}) {
                old_emitter_symbols += count_occurrences(code, token);
            }
            lower_via_action_symbols +=
                count_occurrences(code, "lower_via_action");
            expect(!contains(code, "cfg_emitter.h"), path,
                   "no retired cfg_emitter.h include/reference");
            expect(!has_node_id_minus_one(code), path,
                   "no NodeId.value - 1 indexing");
            expect(!has_node_id_direct_subscript(code), path,
                   "no NodeId direct nodes[...] subscript");
            if (path.find("m1a_observer.") == std::string::npos) {
                expect(!contains(code, "m1a_observer.h"), path,
                       "no gen/product source includes the test-only observer");
            }
        }
        expect(generate_defs == 1, "src/codegen",
               "unique generate_function definition");
        expect(flags_plan_defs == 1, "src/codegen",
               "unique CfgFlagsPlan/analyze_cfg_flags definition");
        // definition + one call from action_lowering_flags.cpp only
        expect(flags_plan_calls == 2, "src/codegen",
               "single flags plan call site (A1 flags view)");
        expect(old_emitter_symbols == 0, "src/codegen",
               "retired CfgEmitter symbols are absent (comments stripped)");
        expect(lower_via_action_symbols == 0, "src/codegen",
               "retired lower_via_action candidate is absent");
        expect(count_occurrences(source, "PassManager manager(") == 1 &&
                   count_occurrences(source, "write_function(") == 1,
               "function_codegen.cpp",
               "one per-call manager and one out::writer call");
        for (const char* token :
             {"thread_local", "static std::map", "static std::vector",
              "static std::unordered_map", ".raw"}) {
            expect(!contains(source, token), "function_codegen.cpp",
                   std::string("product entry forbidden token: ") + token);
        }
    }
}

// M3a-2a D15/P6/P7 contract (replacement for the old result.h marker guard):
// the neutral generation_fallback.h is the single D15 definition, result.h
// includes only it, P6 reads/matches the explicit fallback policy, and P7
// keeps its existing Policy read/stamp without reading fallback rules or
// emitting any termination output.
// L-4: the D15/result portion intentionally overlaps m1a_static_probe as a
// dual-tier guard (m1a-static owns the neutral/M1a boundary; m1b-static owns
// the P6/P7/product contract); both named pure tests keep independent
// coverage and must stay in sync.
void test_d15_fallback_sources() {
    std::string fallback_header;
    std::string result_header;
    std::string p6;
    std::string p7;
    std::string product_entry;
    expect(read_text("src/codegen/generation_fallback.h", &fallback_header),
           "generation_fallback.h", "D15 neutral header readable");
    expect(read_text("src/codegen/result.h", &result_header), "result.h",
           "product result header readable");
    expect(read_text("src/codegen/action_helper_selection.cpp", &p6),
           "action_helper_selection.cpp", "P6 source readable");
    expect(read_text("src/codegen/action_cpp_lowering.cpp", &p7),
           "action_cpp_lowering.cpp", "P7 source readable");
    expect(read_text("src/codegen/function_codegen.cpp", &product_entry),
           "function_codegen.cpp", "product entry readable");

    for (const char* forbidden :
         {"pass_types.h", "barrier_ledger.h", "action_ir.h", "out_model.h",
          "out_builder.h", "out_writer.h", "cfg_emitter.h"}) {
        expect(!include_line_has(fallback_header, forbidden),
               "generation_fallback.h",
               std::string("neutral D15 header must not include ") + forbidden);
    }
    const std::string fallback_code =
        strip_comments_and_strings(fallback_header);
    expect(contains(fallback_code, "enum class GenerationOutcome") &&
               contains(fallback_code, "struct KnownGapFallbackMarker") &&
               contains(fallback_code, "enum class EffectProofKind") &&
               contains(fallback_code, "struct EffectProof {"),
           "generation_fallback.h", "single D15 value definition");
    for (const char* forbidden :
         {"pass_types.h", "barrier_ledger.h", "out_model.h", "out_builder.h",
          "out_writer.h"}) {
        expect(!include_line_has(result_header, forbidden), "result.h",
               std::string("result.h must not include ") + forbidden);
    }
    expect(include_line_has(result_header,
                            "codegen/generation_fallback.h"),
           "result.h", "result.h includes the unique D15 neutral header");
    const std::string result_code = strip_comments_and_strings(result_header);
    expect(contains(result_code, "GenerationOutcome outcome") &&
               contains(result_code, "known_gap_fallback"),
           "result.h", "LeafCodegenResult additive outcome/marker fields");

    const std::string p6_code = strip_comments_and_strings(p6);
    expect(contains(p6_code, "match_generation_fallback_rule"),
           "P6", "P6 matches the explicit fallback policy");
    expect(contains(p6_code, "fallback_policy"),
           "P6", "P6 reads the policy fallback rules");
    expect(contains(p6_code, "InputKind::Policy"),
           "P6", "P6 plan stamp keeps the existing Policy dependency");
    expect(contains(p6_code, "policy->revision"),
           "P6", "P6 validates the fallback policy revision in the snapshot");
    for (const char* forbidden :
         {"KnownGapFallbackMarker", "GeneratedWithKnownGapFallback",
          "known_gap_fallback", "std::abort", "std::terminate",
          "__builtin_trap"}) {
        expect(!contains(p6_code, forbidden), "P6",
               std::string("P6 must not construct a marker/termination: ") +
                   forbidden);
    }

    const std::string p7_code = strip_comments_and_strings(p7);
    expect(contains(p7_code, "view.policy()"), "P7",
           "P7 keeps its existing Policy read/stamp");
    for (const char* forbidden :
         {"fallback_policy", "match_generation_fallback_rule",
          "GenerationFallbackPolicy", "effective_generation_fallback",
          "KnownGapFallbackMarker", "GeneratedWithKnownGapFallback",
          "known_gap_fallback", "std::abort", "std::terminate",
          "__builtin_trap", "FallbackStmt"}) {
        expect(!contains(p7_code, forbidden), "P7",
               std::string("P7 must not read fallback rules or emit a "
                           "termination: ") +
                   forbidden);
    }

    const std::string entry_code = strip_comments_and_strings(product_entry);
    expect(contains(entry_code, "GenerationOutcome::Generated"), "product",
           "clean product success sets the Generated outcome");
    for (const char* forbidden :
         {"KnownGapFallbackMarker", "GeneratedWithKnownGapFallback",
          "known_gap_fallback", "std::abort", "std::terminate",
          "__builtin_trap", "FallbackStmt"}) {
        expect(!contains(entry_code, forbidden), "product",
               std::string("product entry must not set a marker or emit a "
                           "termination: ") +
                   forbidden);
    }
    std::string pass_types;
    if (read_text("src/codegen/pass_types.h", &pass_types)) {
        const std::string pass_code = strip_comments_and_strings(pass_types);
        expect(include_line_has(pass_types, "generation_fallback.h"),
               "pass_types.h", "pass_types.h includes the unique D15 header");
        expect(contains(pass_code, "GenerationFallbackPolicy fallback_policy"),
               "pass_types.h",
               "PolicySnapshot carries the additive fallback policy");
        expect(contains(pass_code, "GenerationFallbackRule"),
               "pass_types.h", "fallback rule type is declared once");
    }
}

// P6 L-3 / P7 L-6: every TU that constructs/destroys FunctionLoweringBinding
// must include out_model.h (directly, or through action_lowering_binding.h,
// which itself must include out_model.h for the complete CommentLine type).
void test_binding_tu_out_model_guard() {
    std::string binding_header;
    expect(read_text("src/codegen/action_lowering_binding.h", &binding_header),
           "action_lowering_binding.h", "binding header readable");
    bool binding_header_includes = false;
    for (const std::string& include : quoted_includes(binding_header)) {
        if (include == "codegen/out_model.h") {
            binding_header_includes = true;
        }
    }
    expect(binding_header_includes, "action_lowering_binding.h",
           "binding header includes out_model.h");
    const std::vector<std::string> files = {
        "src/codegen/action_lowering_binding.cpp",
        "src/codegen/action_cpp_lowering.cpp",
        "src/codegen/action_lowering.cpp",
        "src/codegen/function_codegen.cpp",
        "tests/action_pipeline_harness.h",
        "tests/m1b_lowering_probe.cpp",
        "tests/m1b_plan_call_probe.cpp",
        "tests/m1b_regression_probe.cpp",
        "tests/cfg_emitter_characterization_probe.cpp",
        "tests/cfg_emitter_output_patterns_probe.cpp",
        "tests/v3_cfg_codegen_probe.cpp",
        "tests/v3_cfg_sar_probe.cpp",
        "tests/pass_data_probe.cpp",
        "tests/pass_ledger_probe.cpp",
    };
    for (const std::string& file : files) {
        std::string text;
        const bool ok = read_text(file, &text);
        expect(ok, file, "binding-using TU readable");
        if (!ok) {
            continue;
        }
        bool has_out_model = false;
        for (const std::string& include : quoted_includes(text)) {
            if (include == "codegen/out_model.h" ||
                include == "codegen/action_lowering_binding.h" ||
                include == "action_pipeline_harness.h") {
                has_out_model = true;
            }
        }
        expect(has_out_model, file,
               "binding-using TU includes out_model.h or the binding header");
    }
}

void test_cmake_boundaries() {
    std::string cmake;
    const bool ok = read_text("CMakeLists.txt", &cmake);
    expect(ok, "CMakeLists.txt", "readable CMakeLists.txt");
    if (!ok) {
        return;
    }
    const std::string pass_block = strip_cmake_comments(
        block_after(cmake, "add_library(age_engine_pass STATIC"));
    const std::string gen_block = strip_cmake_comments(
        block_after(cmake, "add_library(age_engine_gen STATIC"));
    const std::string build_block = strip_cmake_comments(
        block_after(cmake, "add_library(age_engine_build STATIC"));
    const std::string product_block = strip_cmake_comments(
        block_after(cmake, "add_executable(age-engine"));
    const std::vector<std::string> pipeline_sources = {
        "flags_plan.cpp",       "action_ir.cpp",
        "action_extract.cpp",   "action_analysis.cpp",
        "action_lowering_flags.cpp", "action_lowering_inputs.cpp",
        "action_call_resolution.cpp", "action_plan_binding.cpp",
        "action_effect_validation.cpp", "action_helper_selection.cpp",
        "action_lowering.cpp",  "action_lowering_binding.cpp",
        "action_cpp_lowering.cpp", "analysis_store.cpp",
        "module_data_ir.cpp",   "barrier_ledger.cpp",
        "helper_catalog.cpp",   "pass_pipeline.cpp",
    };
    for (const std::string& source : pipeline_sources) {
        expect(gen_block.find(source) != std::string::npos,
               "CMakeLists.txt", "age_engine_gen source " + source);
        expect(pass_block.find(source) == std::string::npos,
               "CMakeLists.txt",
               "age_engine_pass must not duplicate pipeline source " + source);
        expect(build_block.find(source) == std::string::npos,
               "CMakeLists.txt",
               "age_engine_build must not reference pipeline source " + source);
        expect(product_block.find(source) == std::string::npos,
               "CMakeLists.txt",
               "product target must not reference pipeline source " + source);
    }
    // age_engine_pass keeps only the test-only observer and links gen.
    expect(pass_block.find("m1a_observer.cpp") != std::string::npos,
           "CMakeLists.txt", "age_engine_pass keeps m1a_observer.cpp");
    expect(gen_block.find("m1a_observer.cpp") == std::string::npos,
           "CMakeLists.txt",
           "age_engine_gen does not contain the test-only observer");
    expect(pass_block.find("age_engine_gen") != std::string::npos,
           "CMakeLists.txt", "age_engine_pass links/depends on age_engine_gen");
    expect(gen_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age_engine_gen must not depend on age_engine_pass");
    // M1b-1c shared entry unit is a gen source (product + pipeline use it).
    expect(gen_block.find("generation_entry.cpp") != std::string::npos,
           "CMakeLists.txt",
           "age_engine_gen includes the shared generation_entry source");
    expect(pass_block.find("generation_entry.cpp") == std::string::npos,
           "CMakeLists.txt",
           "age_engine_pass does not duplicate shared generation_entry source");
    expect(build_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age_engine_build must not link age_engine_pass");
    expect(product_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt", "age-engine must not link age_engine_pass");
    for (const char* retired :
         {"cfg_emitter.cpp", "action_generate_candidate.cpp"}) {
        expect(gen_block.find(retired) == std::string::npos &&
                   pass_block.find(retired) == std::string::npos,
               "CMakeLists.txt",
               std::string("retired source is not compiled: ") + retired);
    }
    for (const char* test_name :
         {"age-engine-03-m1b-plan-call", "age-engine-03-m1b-static",
          "age-engine-03-m1b-lowering",
          "age-engine-03-m1b-regression"}) {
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
    // P6/P7 probe targets link the test-only pass library (which depends on
    // gen); the current-output regression probe links gen directly.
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
    const std::string regression_block =
        block_after(cmake, "add_executable(age_engine_03_m1b_regression_probe");
    expect(!regression_block.empty(), "CMakeLists.txt",
           "age_engine_03_m1b_regression_probe target exists");
    expect(regression_block.find("age_engine_gen") != std::string::npos,
           "CMakeLists.txt",
           "m1b-regression probe links the gen action pipeline");
    expect(regression_block.find("age_engine_pass") == std::string::npos,
           "CMakeLists.txt",
           "m1b-regression probe needs no pass-only observer");
    expect(regression_block.find("age_engine_build") == std::string::npos,
           "CMakeLists.txt",
           "m1b-regression probe must not link age_engine_build");
}

}  // namespace

int main() {
    test_shared_validator();
    test_candidate_pass_sources();
    test_m2_policy_sources();
    test_p7_lowering_sources();
    test_product_driver_source();
    test_d15_fallback_sources();
    test_binding_tu_out_model_guard();
    test_cmake_boundaries();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1b_static_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1b_static_probe: %d checks passed\n", g_checks);
    return 0;
}
