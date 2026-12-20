// Module 03 M1a-2 static source/link-boundary probe (pure read-only scan).
//
// Strips comments/string literals and checks the M1a-2 production files for
// forbidden includes/calls/global-cache patterns, product no-touch boundaries,
// PassView/PassInput shape, and the CMake link/test-tier boundaries. It is not
// a semantic proof; it only prevents obvious second-backend/global-cache or
// product-coupling regressions. Uses AGE_ENGINE_SOURCE_DIR; reads no asset.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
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

bool is_identifier_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// Whole-identifier scan for native-boundary symbol checks. It avoids matching
// unrelated compounds such as abi::CleanupOwner when the forbidden token is
// "Owner".
bool contains_identifier(const std::string& text, const std::string& token) {
    for (std::size_t pos = text.find(token); pos != std::string::npos;
         pos = text.find(token, pos + 1)) {
        const bool left =
            pos == 0 || !is_identifier_char(text[pos - 1]);
        const std::size_t end = pos + token.size();
        const bool right =
            end >= text.size() || !is_identifier_char(text[end]);
        if (left && right) {
            return true;
        }
    }
    return false;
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

bool file_exists(const std::string& relative) {
    std::ifstream file(source_path(relative), std::ios::binary);
    return static_cast<bool>(file);
}

std::string dirname_of(const std::string& relative) {
    const std::size_t slash = relative.find_last_of('/');
    return slash == std::string::npos ? std::string()
                                      : relative.substr(0, slash + 1);
}

bool resolve_local_include(const std::string& include,
                           const std::string& from_file,
                           std::string* resolved) {
    const std::string candidates[] = {
        std::string("src/") + include,
        std::string("src/codegen/") + include,
        std::string("include/") + include,
        dirname_of(from_file) + include,
    };
    for (const std::string& candidate : candidates) {
        if (!candidate.empty() && file_exists(candidate)) {
            *resolved = candidate;
            return true;
        }
    }
    return false;
}

std::vector<std::string> quoted_includes(const std::string& text) {
    std::vector<std::string> result;
    const std::string comments = strip_comments(text);
    std::istringstream stream(comments);
    std::string line;
    while (std::getline(stream, line)) {
        const std::size_t p = line.find_first_not_of(" \t");
        if (p == std::string::npos) {
            continue;
        }
        if (line.compare(p, 8, "#include") != 0) {
            continue;
        }
        const std::size_t q = line.find('"', p + 8);
        if (q == std::string::npos) {
            continue;  // angle-bracket (system) include
        }
        const std::size_t r = line.find('"', q + 1);
        if (r == std::string::npos) {
            continue;
        }
        result.push_back(line.substr(q + 1, r - q - 1));
    }
    return result;
}

// Recursive local include closure (src/, src/codegen/, include/, then the
// including file's directory). Unresolved quoted includes are reported and
// fail the guard; they are never treated as success.
void collect_include_closure(const std::string& start,
                             std::set<std::string>* closure,
                             std::vector<std::string>* unresolved) {
    std::vector<std::string> queue = {start};
    while (!queue.empty()) {
        const std::string file = queue.back();
        queue.pop_back();
        if (!closure->insert(file).second) {
            continue;
        }
        std::string text;
        if (!read_text(file, &text)) {
            unresolved->push_back(file + " (unreadable)");
            continue;
        }
        for (const std::string& include : quoted_includes(text)) {
            std::string resolved;
            if (!resolve_local_include(include, file, &resolved)) {
                unresolved->push_back(file + " -> " + include);
                continue;
            }
            if (closure->count(resolved) == 0) {
                queue.push_back(resolved);
            }
        }
    }
}

bool basename_is_out_header(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    const std::string base =
        slash == std::string::npos ? path : path.substr(slash + 1);
    // M3a-1: out_trace.h is the neutral B6 path/TextRange/WriterTrace value
    // header (no out model/writer dependency), so the M1a neutral files may
    // include it; out_model/out_builder/out_writer stay forbidden.
    if (base == "out_trace.h") {
        return false;
    }
    return base == "cfg_emitter.h" || base.rfind("out_", 0) == 0;
}

std::string basename_of(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Best-effort static scan for NodeId.value - 1 (u/U) and NodeId direct
// subscripts (nodes[...value...]). The real guarantee is the NodeId helper API
// plus review, not this string scan.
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

std::string lower_ascii(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

struct CmakeTestEntry {
    std::string name;
    bool top_level = false;
};

// Minimal CMake control-block scanner for THIS probe's named-test check only.
// It does not replace tools/lib/ledger.mjs cmakeTestTier(); tests must not rely
// on it as the toolchain tier authority.
std::vector<CmakeTestEntry> scan_cmake_tests(const std::string& text) {
    std::vector<CmakeTestEntry> tests;
    int depth = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == '#') {
            while (i < text.size() && text[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '"') {
            ++i;
            while (i < text.size()) {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    i += 2;
                    continue;
                }
                if (text[i] == '"') {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            const std::size_t start = i;
            while (i < text.size() &&
                   (std::isalnum(static_cast<unsigned char>(text[i])) ||
                    text[i] == '_')) {
                ++i;
            }
            const std::string command =
                lower_ascii(text.substr(start, i - start));
            std::size_t j = i;
            while (j < text.size() &&
                   (text[j] == ' ' || text[j] == '\t' || text[j] == '\n' ||
                    text[j] == '\r')) {
                ++j;
            }
            if (j >= text.size() || text[j] != '(') {
                continue;
            }
            const std::size_t arg_start = j + 1;
            int paren = 1;
            std::size_t k = arg_start;
            while (k < text.size() && paren > 0) {
                const char d = text[k];
                if (d == '"') {
                    ++k;
                    while (k < text.size()) {
                        if (text[k] == '\\' && k + 1 < text.size()) {
                            k += 2;
                            continue;
                        }
                        if (text[k] == '"') {
                            ++k;
                            break;
                        }
                        ++k;
                    }
                    continue;
                }
                if (d == '#') {
                    while (k < text.size() && text[k] != '\n') {
                        ++k;
                    }
                    continue;
                }
                if (d == '(') {
                    ++paren;
                } else if (d == ')') {
                    --paren;
                    if (paren == 0) {
                        break;
                    }
                }
                ++k;
            }
            const std::string args =
                text.substr(arg_start, k > arg_start ? k - arg_start : 0);
            if (command == "if" || command == "foreach" ||
                command == "function" || command == "macro" ||
                command == "while" || command == "block") {
                ++depth;
            } else if (command == "endif" || command == "endforeach" ||
                       command == "endfunction" || command == "endmacro" ||
                       command == "endwhile" || command == "endblock") {
                if (depth > 0) {
                    --depth;
                }
            } else if (command == "elseif" || command == "else") {
                // stays in the current if block
            }
            if (command == "add_test") {
                std::vector<std::string> tokens;
                std::size_t t = 0;
                while (t < args.size()) {
                    while (t < args.size() &&
                           std::isspace(static_cast<unsigned char>(args[t]))) {
                        ++t;
                    }
                    if (t >= args.size() || args[t] == '#') {
                        break;
                    }
                    if (args[t] == '"') {
                        ++t;
                        std::string token;
                        while (t < args.size()) {
                            if (args[t] == '\\' && t + 1 < args.size()) {
                                token += args[t + 1];
                                t += 2;
                                continue;
                            }
                            if (args[t] == '"') {
                                ++t;
                                break;
                            }
                            token += args[t];
                            ++t;
                        }
                        tokens.push_back(std::move(token));
                        continue;
                    }
                    const std::size_t token_start = t;
                    while (t < args.size() &&
                           !std::isspace(static_cast<unsigned char>(args[t])) &&
                           args[t] != '(' && args[t] != ')') {
                        ++t;
                    }
                    tokens.push_back(
                        args.substr(token_start, t - token_start));
                }
                std::string test_name;
                for (std::size_t t = 0; t + 1 < tokens.size(); ++t) {
                    if (lower_ascii(tokens[t]) == "name") {
                        test_name = tokens[t + 1];
                        break;
                    }
                }
                CmakeTestEntry entry;
                entry.name = std::move(test_name);
                entry.top_level = depth == 0;
                tests.push_back(std::move(entry));
            }
            i = (k < text.size()) ? k + 1 : k;
            continue;
        }
        ++i;
    }
    return tests;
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
        "src/codegen/generation_fallback.h",
        "src/codegen/action_ir.h",
        "src/codegen/action_ir.cpp",
        "src/codegen/action_extract.h",
        "src/codegen/action_extract.cpp",
        "src/codegen/action_analysis.h",
        "src/codegen/action_analysis.cpp",
        "src/codegen/action_lowering_flags.h",
        "src/codegen/action_lowering_flags.cpp",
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
        "src/codegen/flags_plan.h",
        "src/codegen/flags_plan.cpp",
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
    const std::string flags_view = "src/codegen/action_lowering_flags.cpp";
    const std::string flags_plan = "src/codegen/flags_plan.cpp";
    for (const std::string& file : files) {
        std::string text;
        if (!read_text(file, &text)) {
            expect(false, file, "missing production source");
            continue;
        }
        const std::string comments = strip_comments(text);
        const std::string code = strip_comments_and_strings(text);
        // M1b-2: there is no cfg_emitter.h include exception anymore. The
        // flags plan is neutral flags_plan.{h,cpp}; only its definition
        // (flags_plan.cpp) and the single flags view projection
        // (action_lowering_flags.cpp) may mention analyze_cfg_flags.
        for (const std::string& header : forbidden_headers) {
            expect(!include_line_has(comments, header), file,
                   "forbidden include " + header);
        }
        if (file == flags_plan) {
            expect(contains(code, "CfgFlagsPlan analyze_cfg_flags("), file,
                   "single flags plan definition");
        } else if (file == "src/codegen/flags_plan.h") {
            expect(contains(code, "CfgFlagsPlan analyze_cfg_flags("), file,
                   "neutral flags plan declaration");
        } else if (file == flags_view) {
            expect(contains(code, "analyze_cfg_flags(cfg)"), file,
                   "flags view calls the single flags plan");
        } else {
            expect(!contains(code, "analyze_cfg_flags"), file,
                   "only the flags view/flags plan may reference "
                   "analyze_cfg_flags");
        }
        for (const std::string& identifier : forbidden_identifiers) {
            if (file == "src/codegen/pass_pipeline.h" &&
                identifier == "out::") {
                // M1b P-5 additive output slot: only the out::Function pointer
                // type (forward-declared, no out model/syntax include) is
                // allowed in the pass-pipeline value types.
                std::string scrubbed = code;
                const std::string allowed = "out::Function";
                for (std::size_t p = scrubbed.find(allowed);
                     p != std::string::npos;
                     p = scrubbed.find(allowed, p + allowed.size())) {
                    scrubbed.replace(p, allowed.size(), "OUTPUT_FN_TYPE");
                }
                expect(!contains(scrubbed, identifier), file,
                       "forbidden identifier " + identifier +
                           " (only out::Function is allowed)");
                continue;
            }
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
        // Best-effort NodeId-shape scan (the real guarantee is the helper
        // API + review; legal i-1 loop indices remain allowed).
        expect(!has_node_id_minus_one(code), file,
               "no NodeId.value - 1 indexing");
        expect(!has_node_id_direct_subscript(code), file,
               "no NodeId direct nodes[...] subscript");
    }
    // M1b-2 flags plan migration: the old bridge/exception is gone. The flags
    // view is a product gen TU that calls the single neutral analyze_cfg_flags
    // from flags_plan.h; its direct includes are limited to the view, the
    // neutral flags plan and validator.h.
    {
        std::string text;
        if (read_text(flags_view, &text)) {
            const std::string comments = strip_comments(text);
            const std::string code = strip_comments_and_strings(text);
            expect(contains(code, "analyze_cfg_flags"), flags_view,
                   "flags view calls the single analyze_cfg_flags");
            expect(contains(code, "CfgFlagsPlan"), flags_view,
                   "flags view reads the neutral CfgFlagsPlan");
            for (const char* token :
                 {"CfgEmitter", "CfgEmitError", "out::", "FunctionTable",
                  "analyze_function(", "decode_instruction(", "build_cfg(",
                  "generate_function(", "resolve_call_plans(", ".raw",
                  "emit_insn("}) {
                expect(!contains(code, token), flags_view,
                       std::string("flags view forbidden symbol ") + token);
            }
            for (const std::string& include : quoted_includes(text)) {
                const std::string base = basename_of(include);
                const bool allowed =
                    base == "action_lowering_flags.h" ||
                    base == "flags_plan.h" || base == "validator.h";
                expect(allowed, flags_view,
                       "flags view direct include is whitelisted: " + include);
            }
            expect(!include_line_has(comments, "cfg_emitter.h"), flags_view,
                   "flags view does not include cfg_emitter.h");
        } else {
            expect(false, flags_view, "missing flags view TU");
        }
    }
    expect(!file_exists("src/codegen/cfg_emitter.h"),
           "src/codegen/cfg_emitter.h",
           "retired emitter header is deleted");
    expect(!file_exists("src/codegen/cfg_emitter.cpp"),
           "src/codegen/cfg_emitter.cpp",
           "retired emitter source is deleted");
    // Recursive local include closure: every neutral M1a file has zero
    // cfg_emitter.h / out_* hits. Unresolved local includes fail the guard.
    {
        std::vector<std::string> unresolved;
        std::size_t hits_total = 0;
        for (const std::string& file : files) {
            std::set<std::string> closure;
            collect_include_closure(file, &closure, &unresolved);
            std::vector<std::string> hits;
            for (const std::string& reached : closure) {
                if (basename_is_out_header(reached)) {
                    hits.push_back(basename_of(reached));
                }
            }
            std::sort(hits.begin(), hits.end());
            hits.erase(std::unique(hits.begin(), hits.end()), hits.end());
            hits_total += hits.size();
            expect(hits.empty(), file,
                   "transitive cfg_emitter.h/out_* include is forbidden");
        }
        for (const std::string& item : unresolved) {
            expect(false, "include-closure", "unresolved local include: " + item);
        }
        expect(hits_total == 0, "include-closure",
               "all neutral M1a files have zero cfg_emitter.h/out_* hits");
        std::printf(
            "m1a_static_probe: M1b-2 flags plan closure hits: %zu "
            "(no cfg_emitter.h exception)\n",
            hits_total);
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

void test_frontend_report_boundary() {
    // M3b-1 H1: the unique frontend and its native FrontendReport may not
    // (directly or transitively) include/reference coverage/pass/action_ir
    // types. The classifier/table and window helper stay single-defined.
    const std::vector<std::string> frontend_files = {
        "src/codegen/validator.h", "src/codegen/validator.cpp"};
    const std::vector<std::string> forbidden_headers = {
        "barrier_ledger.h", "pass_types.h", "action_ir.h"};
    std::vector<std::string> unresolved;
    for (const std::string& file : frontend_files) {
        std::string text;
        if (!read_text(file, &text)) {
            expect(false, file, "missing frontend source");
            continue;
        }
        const std::string comments = strip_comments(text);
        for (const std::string& header : forbidden_headers) {
            expect(!include_line_has(comments, header), file,
                   "frontend file must not include " + header);
        }
        std::set<std::string> closure;
        collect_include_closure(file, &closure, &unresolved);
        for (const std::string& reached : closure) {
            const std::string base = basename_of(reached);
            for (const std::string& header : forbidden_headers) {
                expect(base != header, file,
                       "frontend transitive include must not reach " + header);
            }
        }
        const std::string code = strip_comments_and_strings(text);
        for (const char* token :
             {"CoverageItem", "PassDiagnostic", "DropDecision", "KnownGap",
              "BarrierId", "ItemKind", "GapReason", "Owner"}) {
            expect(!contains_identifier(code, token), file,
                   std::string("frontend native boundary forbids symbol ") +
                       token);
        }
    }
    for (const std::string& item : unresolved) {
        expect(false, "frontend-include-closure",
               "unresolved local include: " + item);
    }
    {
        std::string header;
        if (read_text("src/codegen/validator.h", &header)) {
            const std::string code = strip_comments_and_strings(header);
            for (const char* token :
                 {"enum class FrontendStage", "struct FrontendReport",
                  "analyze_ok", "cfg_completed", "failed_stage",
                  "failure_code", "failure_ea", "reachable_insn_eas",
                  "has_reachable_evidence"}) {
                expect(contains(code, token), "src/codegen/validator.h",
                       std::string("FrontendReport native field/type: ") +
                           token);
            }
            expect(contains(code, "normalize_frontend_windows"),
                   "src/codegen/validator.h",
                   "unique frontend window helper is declared");
            expect(!contains(code, "classify_union_callback") &&
                       !contains(code, "classify_union_instruction_impl"),
                   "src/codegen/validator.h",
                   "classifier table stays in the validator TU");
        } else {
            expect(false, "src/codegen/validator.h",
                   "missing validator header");
        }
    }
    // Single analyzer/classifier/structure/window implementation in
    // src/codegen. Other sources may call the public analyzer/window helper
    // but may not define a second copy of the union classifier or window
    // normalization.
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<std::string> files;
    for (const fs::directory_entry& entry :
         fs::directory_iterator(source_path("src/codegen"), ec)) {
        if (!ec && entry.is_regular_file() &&
            (entry.path().extension() == ".h" ||
             entry.path().extension() == ".cpp")) {
            files.push_back(entry.path().string());
        }
    }
    std::sort(files.begin(), files.end());
    expect(!files.empty(), "src/codegen",
           "enumerated codegen sources for frontend boundary scan");
    bool validator_cpp_has_analyzer = false;
    bool validator_cpp_has_classifier = false;
    bool validator_cpp_has_window_helper = false;
    for (const std::string& path : files) {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            continue;
        }
        std::ostringstream stream;
        stream << file.rdbuf();
        const std::string code = strip_comments_and_strings(stream.str());
        const std::string base =
            std::filesystem::path(path).filename().string();
        if (base == "validator.cpp") {
            validator_cpp_has_analyzer =
                contains(code, "bool analyze_function(");
            validator_cpp_has_classifier =
                contains(code, "classify_union_instruction_impl(") &&
                contains(code, "classify_union_callback(");
            validator_cpp_has_window_helper =
                contains(code, "bool normalize_frontend_windows(") &&
                contains(code, "normalize_frontend_windows(code");
            continue;
        }
        const bool is_cpp = base.size() > 4 &&
                            base.compare(base.size() - 4, 4, ".cpp") == 0;
        if (is_cpp) {
            expect(!contains(code, "bool analyze_function("), base,
                   "no second analyze_function definition");
        }
        expect(!contains(code, "classify_union_instruction_impl") &&
                   !contains(code, "classify_union_callback") &&
                   !contains(code, "recognize_function_structure"),
               base, "no second union classifier/structure table");
        expect(base == "validator.h" ||
                   !contains(code, "normalize_frontend_windows"),
               base, "no second frontend window helper");
    }
    expect(validator_cpp_has_analyzer, "src/codegen/validator.cpp",
           "single analyze_function definition");
    expect(validator_cpp_has_classifier, "src/codegen/validator.cpp",
           "single union classifier table");
    expect(validator_cpp_has_window_helper, "src/codegen/validator.cpp",
           "single frontend window helper definition/call");
}

void test_product_no_touch_and_fallback_shape() {
    // Lower-layer product/gen sources stay free of the action-pipeline
    // headers; only the single product entry function_codegen.cpp (and the
    // pipeline units themselves) consume them.
    const std::vector<std::string> product_files = {
        "src/codegen/out_writer.cpp", "src/codegen/out_builder.cpp",
        "src/codegen/generation_validation.cpp", "src/codegen/validator.cpp",
        "src/codegen/call_plan_resolver.cpp",
        // M1b-1a shared validator (product/gen source) must stay free of
        // M1a/M1b pipeline headers as well (L-3).
        "src/codegen/function_validation.h", "src/codegen/function_validation.cpp",
        "src/codegen/diagnostic_util.h",
    };
    const std::vector<std::string> m1a_headers = {
        "action_ir.h",      "action_extract.h",   "action_analysis.h",
        "analysis_store.h", "pass_pipeline.h",    "barrier_ledger.h",
        "helper_catalog.h", "module_data_ir.h",   "m1a_observer.h",
        "pass_types.h",     "flags_plan.h",
        "action_lowering_inputs.h", "action_lowering.h",
        "action_call_resolution.h", "action_plan_binding.h",
        "action_effect_validation.h", "action_helper_selection.h",
        "action_lowering_binding.h", "action_cpp_lowering.h",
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
    // M1b-2 product entry: function_codegen.cpp is the single action-pipeline
    // caller. It must run the fixed pass order, use the single writer, and
    // contain no retired per-instruction emitter/support/flags logic.
    {
        std::string text;
        if (read_text("src/codegen/function_codegen.cpp", &text)) {
            const std::string code = strip_comments_and_strings(text);
            for (const char* token :
                 {"CfgEmitter", "CfgEmitError", "cfg_emitter.h", "emit_insn(",
                  "emit_mov(", "emit_binary(", "emit_call(",
                  "validate_emitter_support(", "analyze_cfg_flags",
                  "CfgFlagsPlan", "lower_via_action", "FunctionTable", ".raw",
                  "map_emit_error("}) {
                expect(!contains(code, token), "function_codegen.cpp",
                       std::string("product entry forbidden token ") + token);
            }
            for (const char* token :
                 {"check_generation_entry(", "PassManager manager(",
                  "P1MachineToActionPass", "P4CallResolutionPass",
                  "P3PlanBindingPass", "P5EffectValidationPass",
                  "A1ActionAnalysesPass", "P6HelperSelectionPass",
                  "P7CppLoweringPass", "write_function("}) {
                expect(contains(code, token), "function_codegen.cpp",
                       std::string("product entry uses ") + token);
            }
        } else {
            expect(false, "src/codegen/function_codegen.cpp",
                   "missing product entry");
        }
    }
    // M3a-2a D15 replacement guard (D-M3-8): the old "marker must not appear
    // in result.h" check is replaced by the single neutral definition rule.
    // L-4: the overlapping D15/result checks in m1b_static_probe are an
    // intentional dual-tier guard (m1a-static owns the neutral/M1a boundary;
    // m1b-static owns the P6/P7/product contract); keep both in sync instead
    // of removing either named pure test's independent coverage.
    // generation_fallback.h is the only D15 value header; result.h may include
    // it (never pass/barrier/out headers); the product path may not construct
    // a KnownGapFallbackMarker or return GeneratedWithKnownGapFallback.
    {
        std::string fallback_header;
        std::string result_header;
        const bool have_fallback =
            read_text("src/codegen/generation_fallback.h", &fallback_header);
        expect(have_fallback, "src/codegen/generation_fallback.h",
               "D15 neutral value header exists");
        if (have_fallback) {
            const std::string fallback_comments =
                strip_comments(fallback_header);
            const std::string fallback_code =
                strip_comments_and_strings(fallback_header);
            for (const char* token :
                 {"enum class GenerationOutcome",
                  "struct KnownGapFallbackMarker", "enum class GapFallback",
                  "using ProductBehavior", "enum class EffectProofKind",
                  "struct EffectProof {"}) {
                expect(contains(fallback_code, token),
                       "src/codegen/generation_fallback.h",
                       std::string("D15 single definition: ") + token);
            }
            for (const char* forbidden :
                 {"pass_types.h", "barrier_ledger.h", "action_ir.h",
                  "out_model.h", "out_builder.h", "out_writer.h",
                  "cfg_emitter.h"}) {
                expect(!include_line_has(fallback_comments, forbidden),
                       "src/codegen/generation_fallback.h",
                       std::string("neutral D15 header must not include ") +
                           forbidden);
            }
        }
        if (read_text("src/codegen/result.h", &result_header)) {
            const std::string result_comments = strip_comments(result_header);
            const std::string result_code =
                strip_comments_and_strings(result_header);
            expect(include_line_has(result_comments,
                                    "codegen/generation_fallback.h"),
                   "src/codegen/result.h",
                   "result.h includes the unique neutral D15 header");
            for (const char* forbidden :
                 {"pass_types.h", "barrier_ledger.h", "action_ir.h",
                  "out_model.h", "out_builder.h", "out_writer.h",
                  "cfg_emitter.h"}) {
                expect(!include_line_has(result_comments, forbidden),
                       "src/codegen/result.h",
                       std::string("result.h must not include ") + forbidden);
            }
            expect(contains(result_code, "GenerationOutcome outcome"),
                   "src/codegen/result.h",
                   "LeafCodegenResult has additive outcome");
            expect(contains(result_code, "known_gap_fallback"),
                   "src/codegen/result.h",
                   "LeafCodegenResult has additive marker field");
        } else {
            expect(false, "src/codegen/result.h", "missing result header");
        }
        // Repo-wide scan: exactly one definition of every D15 value; no
        // product source (outside generation_fallback.h/result.h) names the
        // marker or the fallback outcome.
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<std::string> codegen_files;
        for (const fs::directory_entry& entry :
             fs::directory_iterator(source_path("src/codegen"), ec)) {
            if (!ec && entry.is_regular_file() &&
                (entry.path().extension() == ".h" ||
                 entry.path().extension() == ".cpp")) {
                codegen_files.push_back(entry.path().string());
            }
        }
        std::sort(codegen_files.begin(), codegen_files.end());
        expect(!codegen_files.empty(), "src/codegen",
               "enumerated codegen sources for D15 definition scan");
        std::map<std::string, std::vector<std::string>> definitions;
        std::vector<std::string> marker_names;
        std::vector<std::string> fallback_outcomes;
        std::vector<std::string> marker_fields;
        for (const std::string& path : codegen_files) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                continue;
            }
            std::ostringstream stream;
            stream << file.rdbuf();
            const std::string code =
                strip_comments_and_strings(stream.str());
            const std::string base =
                std::filesystem::path(path).filename().string();
            for (const char* token :
                 {"enum class GenerationOutcome",
                  "struct KnownGapFallbackMarker", "enum class GapFallback",
                  "using ProductBehavior", "enum class EffectProofKind",
                  "struct EffectProof {"}) {
                if (contains(code, token)) {
                    definitions[token].push_back(base);
                }
            }
            if (base != "generation_fallback.h" &&
                base != "result.h" && contains(code, "KnownGapFallbackMarker")) {
                marker_names.push_back(base);
            }
            if (base != "generation_fallback.h" &&
                contains(code, "GeneratedWithKnownGapFallback")) {
                fallback_outcomes.push_back(base);
            }
            if (base != "result.h" && base != "generation_fallback.h" &&
                contains(code, "known_gap_fallback")) {
                marker_fields.push_back(base);
            }
        }
        for (const auto& [token, files] : definitions) {
            expect(files.size() == 1 && files.front() == "generation_fallback.h",
                   "src/codegen",
                   std::string("D15 single definition ") + token +
                       " only in generation_fallback.h");
        }
        expect(marker_names.empty(), "src/codegen",
               "only generation_fallback.h/result.h name KnownGapFallbackMarker");
        expect(fallback_outcomes.empty(), "src/codegen",
               "only generation_fallback.h names GeneratedWithKnownGapFallback");
        expect(marker_fields.empty(), "src/codegen",
               "only result.h carries the known_gap_fallback field");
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
               "A1 reads Machine/Action/Policy plus optional ValidationInputs");
        // M2: A1 may read the optional ValidationInputs accessor, but it must
        // never call the 02 ABI selector/inference or re-merge/validate ABI.
        expect(contains(a1, "view.validation_inputs()"),
               "src/codegen/action_analysis.cpp",
               "A1 reads the optional ValidationInputs accessor (M2)");
        for (const char* forbidden :
             {"select_ecx_role_from_facts", "infer_generic_abi_from_facts",
              "infer_guest_abi", "check_caller_abi",
              "merge_generation_validation", "FunctionTable",
              "resolve_call_plans", "CallEmitPlan", "PlanBundle", "FramePlan",
              "EhEmitPlan", "FunctionLoweringBinding"}) {
            expect(!contains(a1, forbidden), "src/codegen/action_analysis.cpp",
                   std::string("A1 forbidden M2 token: ") + forbidden);
            expect(!contains(strip_comments_and_strings(analysis_header),
                             forbidden),
                   "src/codegen/action_analysis.h",
                   std::string("A1 header forbidden M2 token: ") + forbidden);
        }
        expect(analysis_source.find("abi/abi_inference.h") ==
                       std::string::npos &&
                   analysis_source.find("build/product_function_binding.h") ==
                       std::string::npos,
               "src/codegen/action_analysis.cpp",
               "A1 includes no 02 ABI inference/policy header (M2)");
    }
}

void test_cmake_scanner_self_test() {
    const std::string synthetic =
        "# if(X) add_test(NAME synthetic_comment COMMAND foo)\n"
        "add_test(NAME synthetic_top COMMAND foo)\n"
        "if(FOO)\n"
        "  add_test(NAME synthetic_if COMMAND foo)\n"
        "  if(BAR)\n"
        "    add_test(NAME synthetic_nested_if COMMAND foo)\n"
        "  endif()\n"
        "elseif(BAZ)\n"
        "  add_test(NAME synthetic_elseif COMMAND foo)\n"
        "else()\n"
        "  add_test(NAME synthetic_else COMMAND foo)\n"
        "endif()\n"
        "foreach(X a)\n"
        "  add_test(NAME synthetic_foreach COMMAND foo)\n"
        "endforeach()\n"
        "function(f)\n"
        "  add_test(NAME synthetic_function COMMAND foo)\n"
        "endfunction()\n"
        "macro(m)\n"
        "  add_test(NAME synthetic_macro COMMAND foo)\n"
        "endmacro()\n"
        "while(C)\n"
        "  add_test(NAME synthetic_while COMMAND foo)\n"
        "endwhile()\n"
        "block()\n"
        "  add_test(NAME synthetic_block COMMAND foo)\n"
        "endblock()\n"
        "set(s \"if(X) add_test(NAME synthetic_string COMMAND foo) endif()\")\n";
    const std::vector<CmakeTestEntry> entries =
        scan_cmake_tests(synthetic);
    const auto find_entry = [&](const std::string& name) -> const CmakeTestEntry* {
        for (const CmakeTestEntry& entry : entries) {
            if (entry.name == name) {
                return &entry;
            }
        }
        return nullptr;
    };
    const CmakeTestEntry* top = find_entry("synthetic_top");
    expect(top != nullptr && top->top_level, "cmake-self-test",
           "top-level add_test parses as top-level");
    for (const char* nested :
         {"synthetic_if", "synthetic_nested_if", "synthetic_elseif",
          "synthetic_else", "synthetic_foreach", "synthetic_function",
          "synthetic_macro", "synthetic_while", "synthetic_block"}) {
        const CmakeTestEntry* entry = find_entry(nested);
        expect(entry != nullptr && !entry->top_level, "cmake-self-test",
               std::string("nested add_test parses as nested: ") + nested);
    }
    expect(find_entry("synthetic_string") == nullptr, "cmake-self-test",
           "add_test inside a quoted string is not a command");
    expect(find_entry("synthetic_comment") == nullptr, "cmake-self-test",
           "commented add_test is not a command");
}

void test_cmake_boundaries() {
    test_cmake_scanner_self_test();
    std::string cmake;
    if (!read_text("CMakeLists.txt", &cmake)) {
        expect(false, "CMakeLists.txt", "missing CMakeLists.txt");
        return;
    }
    const std::string pass_block =
        block_after(cmake, "add_library(age_engine_pass STATIC");
    expect(!pass_block.empty(), "CMakeLists.txt",
           "age_engine_pass target exists");
    // M1b-2: age_engine_pass keeps only the test-only observer/glue; all
    // product action-pipeline units moved into age_engine_gen.
    expect(pass_block.find("m1a_observer.cpp") != std::string::npos,
           "CMakeLists.txt", "age_engine_pass keeps m1a_observer.cpp");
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
        expect(pass_block.find(source) == std::string::npos, "CMakeLists.txt",
               "age_engine_pass must not duplicate pipeline source " + source);
    }
    const std::string gen_block =
        block_after(cmake, "add_library(age_engine_gen STATIC");
    for (const std::string& source : pipeline_sources) {
        expect(gen_block.find(source) != std::string::npos, "CMakeLists.txt",
               "age_engine_gen source " + source);
    }
    expect(gen_block.find("m1a_observer.cpp") == std::string::npos,
           "CMakeLists.txt",
           "age_engine_gen must not include test-only m1a_observer.cpp");
    for (const char* retired :
         {"cfg_emitter.cpp", "cfg_emitter.h", "action_generate_candidate"}) {
        expect(gen_block.find(retired) == std::string::npos &&
                   pass_block.find(retired) == std::string::npos,
               "CMakeLists.txt",
               std::string("retired source is not compiled: ") + retired);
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
    const std::vector<CmakeTestEntry> parsed_tests =
        scan_cmake_tests(cmake);
    const auto find_parsed = [&](const std::string& name)
        -> const CmakeTestEntry* {
        for (const CmakeTestEntry& entry : parsed_tests) {
            if (entry.name == name) {
                return &entry;
            }
        }
        return nullptr;
    };
    for (const char* test_name :
         {"age-engine-03-action-ir", "age-engine-03-pass-data",
          "age-engine-03-pass-ledger", "age-engine-03-fallback-policy",
          "age-engine-03-m1a-static", "age-engine-03-m1a-flags-lowering",
          "age-engine-03-m1a-sparse", "age-engine-03-m1b-plan-call",
          "age-engine-03-m1b-static", "age-engine-03-m1b-lowering",
          "age-engine-03-m1b-regression",
          "age-engine-03-m2-availability",
          "age-engine-03-m4-idiom", "age-engine-03-m4-static"}) {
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
        const CmakeTestEntry* parsed = find_parsed(test_name);
        expect(parsed != nullptr && parsed->top_level, "CMakeLists.txt",
               std::string("CMake control-block scan: add_test must be "
                           "top-level unconditional: ") +
                   test_name);
    }
    const CmakeTestEntry* coverage_real =
        find_parsed("age-engine-03-coverage-real");
    expect(coverage_real != nullptr && !coverage_real->top_level,
           "CMakeLists.txt",
           "coverage-real registration stays inside the asset gate");
    // L-6 scanner scope note: the authoritative tier parser is
    // tools/lib/ledger.mjs cmakeTestTier(); this scanner only serves the
    // named tests above and must not be cited as that authority.
}

}  // namespace

int main() {
    test_new_production_files();
    test_frontend_report_boundary();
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
