// Module 03 M3a-1 pure barrier-coverage probe (design-03-m3-coverage §6.1).
//
// Synthetic-only: no AGE asset, no product/age_engine_build link, no count or
// real-EA pins. Covers BarrierSpec/whitelist, B0/B1 root batch kinds, B6
// canonical OutNodePath/TextRange/writer trace (success/failure), B6 owner
// batch, failed-pass declared-domain/uncommitted (H5), B2 merge authority (M2),
// canonical gap/item ids, sidecar schema/order/determinism and old JSON static
// compatibility.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"
#include "codegen/action_extract.h"
#include "codegen/analysis_projection.h"
#include "codegen/barrier_ledger.h"
#include "codegen/barrier_sidecar.h"
#include "codegen/generation_observer.h"
#include "codegen/m1a_observer.h"
#include "codegen/out_model.h"
#include "codegen/out_trace.h"
#include "codegen/out_writer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/validator.h"

#ifndef AGE_ENGINE_SOURCE_DIR
#define AGE_ENGINE_SOURCE_DIR "."
#endif

using namespace age::engine;
using namespace age::engine::codegen;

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

std::size_t count_occurrences(const std::string& text,
                              const std::string& needle) {
    if (needle.empty()) {
        return 0;
    }
    std::size_t count = 0;
    for (std::size_t p = text.find(needle); p != std::string::npos;
         p = text.find(needle, p + needle.size())) {
        ++count;
    }
    return count;
}

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

bool is_identifier_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool contains_identifier(const std::string& text, const std::string& token) {
    if (token.empty()) {
        return false;
    }
    for (std::size_t p = text.find(token); p != std::string::npos;
         p = text.find(token, p + token.size())) {
        const bool left_ok =
            p == 0 || !is_identifier_char(text[p - 1]);
        const bool right_ok =
            p + token.size() >= text.size() ||
            !is_identifier_char(text[p + token.size()]);
        if (left_ok && right_ok) {
            return true;
        }
    }
    return false;
}

std::string obligation_object(const std::string& barrier_json,
                              const std::string& id) {
    const std::string needle =
        "{\"id\": \"" + id + "\", \"domain\": \"" + id + "\"";
    const std::size_t begin = barrier_json.find(needle);
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t end = barrier_json.find('}', begin);
    return barrier_json.substr(begin, end == std::string::npos
                                          ? std::string::npos
                                          : end - begin + 1);
}

bool extract_int_field(const std::string& text, const std::string& key,
                       std::size_t* out) {
    const std::size_t key_pos = text.find(key);
    if (key_pos == std::string::npos) {
        return false;
    }
    std::size_t pos = text.find(':', key_pos + key.size());
    if (pos == std::string::npos) {
        return false;
    }
    ++pos;
    while (pos < text.size() && text[pos] == ' ') {
        ++pos;
    }
    if (pos >= text.size() || text[pos] < '0' || text[pos] > '9') {
        return false;
    }
    std::size_t value = 0;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
        value = value * 10 + static_cast<std::size_t>(text[pos] - '0');
        ++pos;
    }
    *out = value;
    return true;
}

std::string global_barrier_substring(const std::string& json,
                                     const std::string& id) {
    const std::size_t barriers = json.find("\"barriers\": [");
    if (barriers == std::string::npos) {
        return {};
    }
    const std::string needle = "\"id\": \"" + id + "\"";
    const std::size_t begin = json.find(needle, barriers);
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t end = json.find("\n    }", begin);
    return json.substr(begin, end == std::string::npos ? std::string::npos
                                                       : end - begin);
}

bool read_text_file(const std::string& path, std::string* out) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::string text;
    char buffer[4096];
    std::size_t read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) != 0) {
        text.append(buffer, read);
    }
    std::fclose(file);
    *out = std::move(text);
    return true;
}

ItemId make_b2_item(guest_ea function_ea, guest_ea source_ea) {
    ItemKey key;
    key.barrier = BarrierId::B2_MachineToAction;
    key.kind = ItemKind::MachineInstruction;
    key.function_ea = function_ea;
    key.source_ea = source_ea;
    return key;
}

ItemId make_action_item(BarrierId barrier, guest_ea function_ea,
                        guest_ea source_ea) {
    ItemKey key;
    key.barrier = barrier;
    key.kind = ItemKind::ActionNode;
    key.function_ea = function_ea;
    key.source_ea = source_ea;
    return key;
}

void append_transformed_action_domain(BarrierLedger* ledger,
                                      BarrierId barrier,
                                      InputDomainId domain_id,
                                      const std::vector<ItemId>& items,
                                      const PassId& pass, Owner owner,
                                      bool action_outputs) {
    InputDomain domain;
    domain.barrier = barrier;
    domain.id = domain_id;
    domain.mode = BarrierDomainMode::Full;
    domain.items = items;
    PassReport report;
    report.manifest.id = pass;
    report.manifest.barrier = barrier;
    report.manifest.owner = owner;
    report.ok = true;
    for (const ItemId& item : items) {
        CoverageItem coverage;
        coverage.barrier = barrier;
        coverage.item = item;
        coverage.kind = item.kind;
        coverage.disposition = CoverageDisposition::Transformed;
        coverage.disposer = pass;
        coverage.owner = owner;
        if (action_outputs) {
            coverage.outputs.push_back(action::NodeId{1});
        } else {
            CoverageOutputRef ref;
            ref.kind = CoverageOutputKind::OutNode;
            ref.out_node_path = item.path;
            coverage.output_refs.push_back(ref);
        }
        report.coverage_items.push_back(std::move(coverage));
    }
    ledger->append_preflighted(report, &domain);
}

out::Function make_traced_function() {
    out::Function fn;
    fn.symbol = "age::engine::generated::f";
    fn.signature.ret.ty = out::Ty::U32;
    fn.signature.name = "f";
    out::ParamDecl param;
    param.type.ty = out::Ty::U32;
    param.name = "base";
    fn.signature.params.push_back(param);
    out::CommentLine comment;
    comment.body = "hello";
    fn.header_comments.push_back(comment);

    // fn.body[0] = u32 t0 = (5u);  (GroupExpr inner)
    out::VarDeclStmt decl;
    decl.var.kind = out::VarKind::Temp;
    decl.var.index = 0;
    decl.type.ty = out::Ty::U32;
    out::Expr inner;
    inner.node = out::IntLit{5, out::IntFormat::DecU32};
    out::GroupExpr group;
    group.inner = std::make_unique<out::Expr>(std::move(inner));
    auto init = std::make_unique<out::Expr>();
    init->node = std::move(group);
    decl.init = std::move(init);
    out::Stmt decl_stmt;
    decl_stmt.node = std::move(decl);
    fn.body.push_back(std::make_unique<out::Stmt>(std::move(decl_stmt)));

    // fn.body[1] = return base;
    out::ReturnStmt ret;
    out::VarExpr var;
    var.var.kind = out::VarKind::Param;
    var.var.index = 0;
    auto value = std::make_unique<out::Expr>();
    value->node = var;
    ret.value = std::move(value);
    out::Stmt ret_stmt;
    ret_stmt.node = std::move(ret);
    fn.body.push_back(std::make_unique<out::Stmt>(std::move(ret_stmt)));
    return fn;
}

out::Function make_reserved_function() {
    out::Function fn;
    fn.symbol = "age::engine::generated::f";
    fn.signature.ret.ty = out::Ty::Void;
    fn.signature.name = "f";
    out::HostCallStmt host;
    host.symbol = "host";
    out::Stmt stmt;
    stmt.node = std::move(host);
    fn.body.push_back(std::make_unique<out::Stmt>(std::move(stmt)));
    return fn;
}

out::Function make_invalid_label_function() {
    out::Function fn;
    fn.symbol = "age::engine::generated::f";
    fn.signature.ret.ty = out::Ty::Void;
    fn.signature.name = "f";
    out::BlockStmt block;
    block.emit_label = true;
    block.emit_braces = false;
    out::Stmt stmt;
    stmt.node = std::move(block);
    fn.body.push_back(std::make_unique<out::Stmt>(std::move(stmt)));
    return fn;
}

void commit_b6_from_trace(BarrierLedger* ledger, guest_ea function_ea,
                          const WriterTrace& trace) {
    std::map<OutNodePath, std::vector<OutputTextRange>> ranges_by_path;
    for (const OutputTextRange& range : trace.ranges) {
        ranges_by_path[range.path].push_back(range);
    }
    OutputToTextBatch batch;
    batch.function_ea = function_ea;
    batch.declared_items =
        out_node_items_from_paths(function_ea, trace.declared_paths);
    for (const OutNodePath& path : trace.declared_paths) {
        CoverageItem item;
        item.barrier = BarrierId::B6_OutputToText;
        item.item = make_out_node_item(function_ea, path);
        item.kind = ItemKind::OutNode;
        item.disposition = CoverageDisposition::Transformed;
        item.disposer = kStageP8OutWriter;
        item.owner = Owner::Module03;
        const auto it = ranges_by_path.find(path);
        if (it != ranges_by_path.end()) {
            for (const OutputTextRange& range : it->second) {
                CoverageOutputRef ref;
                ref.kind = CoverageOutputKind::TextRange;
                ref.out_node_path = path;
                ref.text_range = range;
                item.output_refs.push_back(std::move(ref));
            }
        }
        batch.transformed_items.push_back(std::move(item));
    }
    std::vector<PassDiagnostic> diagnostics;
    CHECK(ledger->commit_output_to_text_batch(batch, &diagnostics));
}

std::vector<OutputTextRange> ranges_for(const WriterTrace& trace,
                                        const std::string& path) {
    std::vector<OutputTextRange> ranges;
    for (const OutputTextRange& range : trace.ranges) {
        if (range.path == path) {
            ranges.push_back(range);
        }
    }
    return ranges;
}

void test_barrier_registry() {
    const auto specs = barrier_specs();
    CHECK(specs.size() == 8);
    BarrierId expected[8] = {
        BarrierId::B0_InstructionToFunction,
        BarrierId::B1_FunctionToMachine,
        BarrierId::B2_MachineToAction,
        BarrierId::B3_PrimitiveToComposite,
        BarrierId::B4_CallSiteAndPlan,
        BarrierId::B5_ActionToOutput,
        BarrierId::B6_OutputToText,
        BarrierId::B7_ModuleData,
    };
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(specs[i].id == expected[i]);
        CHECK(std::string(specs[i].name) == std::string("B") +
                                                  std::to_string(i));
        CHECK(find_barrier_spec(expected[i]) == &specs[i]);
    }
    CHECK(find_barrier_spec(BarrierId::B0_InstructionToFunction)
              ->supports_root_batch);
    CHECK(find_barrier_spec(BarrierId::B1_FunctionToMachine)
              ->supports_root_batch);
    CHECK(!find_barrier_spec(BarrierId::B2_MachineToAction)
               ->supports_root_batch);
    CHECK(find_barrier_spec(BarrierId::B6_OutputToText)
              ->supports_output_batch);
    CHECK(!find_barrier_spec(BarrierId::B6_OutputToText)
               ->supports_not_applicable);
    CHECK(find_barrier_spec(BarrierId::B3_PrimitiveToComposite)
              ->supports_not_applicable);
    CHECK(find_barrier_spec(BarrierId::B7_ModuleData)
              ->supports_not_applicable);
    CHECK(barrier_spec_has_mode(BarrierId::B1_FunctionToMachine,
                                InputDomainId::B1_FrontendAnalyzeFailedRoots,
                                BarrierDomainMode::RootDiagnosticOnly));
    CHECK(!barrier_spec_has_mode(BarrierId::B1_FunctionToMachine,
                                 InputDomainId::B1_FrontendAnalyzeFailedRoots,
                                 BarrierDomainMode::Full));
    CHECK(barrier_spec_has_mode(BarrierId::B2_MachineToAction,
                                InputDomainId::B2_FunctionMachineInstructions,
                                BarrierDomainMode::Full));
    CHECK(barrier_spec_has_mode(BarrierId::B4_CallSiteAndPlan,
                                InputDomainId::B4_PlanBoundActions,
                                BarrierDomainMode::Full));
    CHECK(barrier_spec_has_mode(BarrierId::B6_OutputToText,
                                InputDomainId::B6_OutNodes,
                                BarrierDomainMode::Full));
    CHECK(!barrier_spec_has_mode(BarrierId::B3_PrimitiveToComposite,
                                 InputDomainId::B1_FrontendAnalyzeFailedRoots,
                                 BarrierDomainMode::Full));
    CHECK(barrier_for_input_domain(InputDomainId::B6_OutNodes) ==
          BarrierId::B6_OutputToText);
    CHECK(barrier_for_input_domain(InputDomainId::B0_FunctionCandidates) ==
          BarrierId::B0_InstructionToFunction);
    CHECK(barrier_for_input_domain(InputDomainId::B7_DataObjects) ==
          BarrierId::B7_ModuleData);
    CHECK(barrier_for_input_domain(InputDomainId::None) == BarrierId::None);

    BarrierLedger ledger;
    std::vector<PassDiagnostic> diagnostics;
    CHECK(ledger.mark_barrier_not_applicable(
        BarrierId::B3_PrimitiveToComposite, "no P2", &diagnostics));
    CHECK(ledger.mark_barrier_not_applicable(
        BarrierId::B7_ModuleData, "no ModuleData", &diagnostics));
    CHECK(!ledger.mark_barrier_not_applicable(
        BarrierId::B6_OutputToText, "would hide writer", &diagnostics));
    CHECK(!ledger.mark_barrier_not_applicable(
        BarrierId::B2_MachineToAction, "has pass", &diagnostics));
    CHECK(ledger.not_applicable_reason(BarrierId::B6_OutputToText) ==
          std::nullopt);
}

void test_root_batches() {
    const std::vector<guest_ea> roots = {0x1000u, 0x2000u, 0x3000u};
    const RootCandidateBatch b0 = make_frontend_candidate_batch(roots);
    CHECK(b0.barrier == BarrierId::B0_InstructionToFunction);
    CHECK(b0.domain_id == InputDomainId::B0_FunctionCandidates);
    CHECK(b0.mode == BarrierDomainMode::RootDiagnosticOnly);
    CHECK(b0.gaps.size() == 3);
    for (const KnownGap& gap : b0.gaps) {
        CHECK(gap.item.kind == ItemKind::FunctionCandidate);
        CHECK(gap.recorder == kPassF0FrontendCandidates);
        CHECK(gap.owner == Owner::Module03);
        CHECK(gap.reason == GapReason::FrontendInventoryNotImplemented);
        CHECK(gap.fallback == GapFallback::FailClosed);
        CHECK(gap.product_behavior == ProductBehavior::FailClosed);
    }
    {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        CHECK(ledger.commit_root_candidate_batch(b0, &diagnostics));
        const BarrierSummary summary =
            ledger.summary(BarrierId::B0_InstructionToFunction);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.domain_mode == BarrierDomainMode::RootDiagnosticOnly);
        CHECK(summary.input_items == 3);
        CHECK(summary.known_gaps == 3);
        CHECK(summary.covered == 0);
        CHECK(summary.accounted == 3);
        CHECK(!summary.domain_complete);
        CHECK(!ledger.commit_root_candidate_batch(b0, &diagnostics));
        // B0 cannot be committed through the B1 root batch API.
        RootDiagnosticBatch wrong;
        wrong.barrier = BarrierId::B0_InstructionToFunction;
        wrong.domain_id = InputDomainId::B0_FunctionCandidates;
        wrong.mode = BarrierDomainMode::RootDiagnosticOnly;
        CHECK(!ledger.commit_root_diagnostic_batch(wrong, &diagnostics));
    }
    {
        BarrierLedger ledger;
        RootCandidateBatch bad = b0;
        bad.gaps.front().item.kind = ItemKind::FunctionRoot;
        std::vector<PassDiagnostic> diagnostics;
        CHECK(!ledger.commit_root_candidate_batch(bad, &diagnostics));
        CHECK(ledger.entries(BarrierId::B0_InstructionToFunction).empty());
    }
    {
        BarrierLedger ledger;
        const std::vector<RootFrontendObservation> observations = {
            {0x1000u, true, 0}, {0x2000u, false, 0}};
        const RootDiagnosticBatch batch =
            make_frontend_inventory_batch(observations);
        CHECK(batch.barrier == BarrierId::B1_FunctionToMachine);
        CHECK(batch.domain_id ==
              InputDomainId::B1_FrontendAnalyzeFailedRoots);
        CHECK(batch.gaps.size() == 1);
        CHECK(batch.gaps.front().item.kind == ItemKind::FunctionRoot);
        CHECK(batch.gaps.front().recorder == kPassF1MachineFrontend);
        std::vector<PassDiagnostic> diagnostics;
        CHECK(ledger.commit_root_diagnostic_batch(batch, &diagnostics));
        const BarrierSummary summary =
            ledger.summary(BarrierId::B1_FunctionToMachine);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.domain_mode == BarrierDomainMode::RootDiagnosticOnly);
        CHECK(summary.input_items == 1);
        CHECK(summary.known_gaps == 1);
        CHECK(summary.covered == 0);
        CHECK(summary.accounted == 1);
    }
    // B0/B1 coexist in one fresh ledger without touching each other's domain.
    {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        CHECK(ledger.commit_root_candidate_batch(b0, &diagnostics));
        const std::vector<RootFrontendObservation> obs = {
            {0x1000u, true, 0}, {0x2000u, false, 0}};
        const RootDiagnosticBatch b1 = make_frontend_inventory_batch(obs);
        CHECK(ledger.commit_root_diagnostic_batch(b1, &diagnostics));
        CHECK(ledger.summary(BarrierId::B0_InstructionToFunction).known_gaps ==
              3);
        CHECK(ledger.summary(BarrierId::B1_FunctionToMachine).known_gaps == 1);
    }
}

void test_writer_trace_and_paths() {
    const out::Function fn = make_traced_function();
    out::RenderedFunction plain;
    out::WriterError error;
    CHECK(out::write_function(fn, &plain, &error));

    out::RenderedFunction traced;
    WriterTrace trace;
    CHECK(out::write_function(fn, &traced, &error, &trace));
    CHECK(trace.success);
    CHECK(trace.ranges.size() > 0);
    CHECK(!trace.failed_node_path.has_value());
    CHECK(plain.symbol == traced.symbol);
    CHECK(plain.declaration == traced.declaration);
    CHECK(plain.definition == traced.definition);

    const std::set<std::string> declared(trace.declared_paths.begin(),
                                         trace.declared_paths.end());
    CHECK(declared.size() == trace.declared_paths.size());
    for (const char* path : {"fn", "fn.signature", "fn.signature.ret",
                             "fn.signature.name", "fn.signature.params[0]",
                             "fn.header_comment[0]", "fn.body[0]",
                             "fn.body[0].init", "fn.body[0].init.inner",
                             "fn.body[1]", "fn.body[1].value"}) {
        CHECK(declared.count(path) != 0);
    }
    CHECK(declared.count("fn.symbol") == 0);
    CHECK(declared.count("fn.anchors") == 0);
    CHECK(declared.count("fn.signature.params[0].name") == 0);

    // Ranges: document order (declaration before definition), byte bounds,
    // exact slices.
    bool saw_declaration = false;
    bool saw_definition_after = false;
    for (const OutputTextRange& range : trace.ranges) {
        const std::string& document =
            range.document == kOutputDocumentDeclaration ? traced.declaration
                                                         : traced.definition;
        CHECK(range.byte_begin <= range.byte_end);
        CHECK(range.byte_end <= document.size());
        if (range.document == kOutputDocumentDeclaration) {
            saw_declaration = true;
        } else if (saw_declaration) {
            saw_definition_after = true;
        }
    }
    CHECK(saw_declaration);
    CHECK(saw_definition_after);
    {
        const auto name_ranges = ranges_for(trace, "fn.signature.name");
        CHECK(name_ranges.size() == 2);
        bool saw_decl = false;
        bool saw_def = false;
        for (const OutputTextRange& range : name_ranges) {
            const std::string& document =
                range.document == kOutputDocumentDeclaration
                    ? traced.declaration
                    : traced.definition;
            CHECK(document.substr(static_cast<std::size_t>(range.byte_begin),
                                  static_cast<std::size_t>(range.byte_end -
                                                           range.byte_begin)) ==
                  "f");
            if (range.document == kOutputDocumentDeclaration) {
                saw_decl = true;
            } else {
                saw_def = true;
            }
        }
        CHECK(saw_decl && saw_def);
    }
    {
        const auto value_ranges = ranges_for(trace, "fn.body[1].value");
        CHECK(value_ranges.size() == 1);
        if (!value_ranges.empty()) {
            const OutputTextRange& range = value_ranges.front();
            CHECK(traced.definition.substr(
                      static_cast<std::size_t>(range.byte_begin),
                      static_cast<std::size_t>(range.byte_end -
                                               range.byte_begin)) == "base");
        }
    }
    {
        const auto comment_ranges = ranges_for(trace, "fn.header_comment[0]");
        CHECK(comment_ranges.size() == 1);
        if (!comment_ranges.empty()) {
            const OutputTextRange& range = comment_ranges.front();
            CHECK(traced.definition.substr(
                      static_cast<std::size_t>(range.byte_begin),
                      static_cast<std::size_t>(range.byte_end -
                                               range.byte_begin))
                      .find("// hello") != std::string::npos);
        }
    }
    // Canonical range order.
    for (std::size_t i = 1; i < trace.ranges.size(); ++i) {
        CHECK(!output_text_range_less(trace.ranges[i], trace.ranges[i - 1]));
    }

    // Reserved node: writer failure, no partial TextRange, failed node path.
    {
        const out::Function reserved = make_reserved_function();
        out::RenderedFunction out;
        out::WriterError fail_error;
        WriterTrace fail_trace;
        CHECK(!out::write_function(reserved, &out, &fail_error, &fail_trace));
        CHECK(!fail_trace.success);
        CHECK(fail_trace.ranges.empty());
        CHECK(fail_trace.failed_node_path.has_value() &&
              *fail_trace.failed_node_path == "fn.body[0]");
        CHECK(!fail_trace.declared_paths.empty());
        for (const OutNodePath& path : fail_trace.declared_paths) {
            CHECK(path != "fn.body[0]");  // reserved nodes are not B6 nodes
            CHECK(path != "fn.symbol");
        }
        // Default path keeps the same failure semantics.
        out::WriterError plain_error;
        out::RenderedFunction plain_out;
        CHECK(!out::write_function(reserved, &plain_out, &plain_error));
        CHECK(plain_error.kind == fail_error.kind);
    }
    {
        const out::Function invalid = make_invalid_label_function();
        WriterTrace fail_trace;
        out::WriterError fail_error;
        out::RenderedFunction out;
        CHECK(!out::write_function(invalid, &out, &fail_error, &fail_trace));
        CHECK(!fail_trace.success);
        CHECK(fail_trace.ranges.empty());
        CHECK(fail_trace.failed_node_path.has_value() &&
              *fail_trace.failed_node_path == "fn.body[0]");
    }
    {
        out::Function empty = make_traced_function();
        empty.symbol.clear();
        WriterTrace fail_trace;
        out::WriterError fail_error;
        out::RenderedFunction out;
        CHECK(!out::write_function(empty, &out, &fail_error, &fail_trace));
        CHECK(!fail_trace.success);
        CHECK(fail_trace.ranges.empty());
        CHECK(fail_trace.failed_node_path.has_value() &&
              *fail_trace.failed_node_path == "fn");
    }
}

void test_b6_owner_batch() {
    const guest_ea fn_ea = 0x48000000u;
    const out::Function fn = make_traced_function();
    out::RenderedFunction rendered;
    out::WriterError error;
    WriterTrace trace;
    CHECK(out::write_function(fn, &rendered, &error, &trace));
    {
        BarrierLedger ledger;
        commit_b6_from_trace(&ledger, fn_ea, trace);
        const BarrierSummary summary =
            ledger.summary(BarrierId::B6_OutputToText);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.domain_mode == BarrierDomainMode::Full);
        CHECK(summary.domain_complete);
        CHECK(summary.input_items == trace.declared_paths.size());
        CHECK(summary.transformed == trace.declared_paths.size());
        CHECK(summary.covered == trace.declared_paths.size());
        CHECK(summary.known_gaps == 0 && summary.unaccounted == 0);
        const auto entries = ledger.entries(BarrierId::B6_OutputToText);
        CHECK(entries.size() == trace.declared_paths.size());
        for (const CoverageLedgerEntry& entry : entries) {
            CHECK(entry.kind == ItemKind::OutNode);
            CHECK(!entry.item.path.empty());
            CHECK(!entry.output_refs.empty());
            CHECK(entry.outputs.empty());
            for (const CoverageOutputRef& ref : entry.output_refs) {
                CHECK(ref.kind == CoverageOutputKind::TextRange);
                CHECK(ref.text_range.has_value());
                CHECK(ref.text_range->path == entry.item.path);
            }
        }
        // Duplicate / missing / conflicting range batches fail atomically.
        OutputToTextBatch missing;
        missing.function_ea = fn_ea;
        missing.declared_items =
            out_node_items_from_paths(fn_ea, trace.declared_paths);
        std::vector<PassDiagnostic> diagnostics;
        CHECK(!ledger.commit_output_to_text_batch(missing, &diagnostics));
        OutputToTextBatch wrong_range;
        wrong_range.function_ea = fn_ea;
        wrong_range.declared_items = {
            out_node_items_from_paths(fn_ea, trace.declared_paths).front()};
        CoverageItem bad;
        bad.barrier = BarrierId::B6_OutputToText;
        bad.item = wrong_range.declared_items.front();
        bad.kind = ItemKind::OutNode;
        bad.disposition = CoverageDisposition::Transformed;
        bad.disposer = kStageP8OutWriter;
        bad.owner = Owner::Module03;
        CoverageOutputRef ref;
        ref.kind = CoverageOutputKind::TextRange;
        ref.out_node_path = "fn.other";
        OutputTextRange range;
        range.path = "fn.other";
        range.document = kOutputDocumentDefinition;
        range.byte_begin = 0;
        range.byte_end = 1;
        ref.text_range = range;
        bad.output_refs.push_back(std::move(ref));
        wrong_range.transformed_items.push_back(bad);
        CHECK(!ledger.commit_output_to_text_batch(wrong_range, &diagnostics));
    }
    {
        BarrierLedger ledger;
        const std::vector<CoverageItem> failed =
            make_output_writer_failed_items(fn_ea, trace.declared_paths);
        CHECK(failed.size() == trace.declared_paths.size());
        for (const CoverageItem& item : failed) {
            CHECK(item.barrier == BarrierId::B6_OutputToText);
            CHECK(item.kind == ItemKind::OutNode);
            CHECK(item.disposition == CoverageDisposition::Unaccounted);
            CHECK(item.reason == UnaccountedReason::OutputWriterFailed);
            CHECK(item.owner == Owner::Module03);
            CHECK(item.output_refs.empty());
            CHECK(item.disposer.empty());
        }
    }
}

class FailingPass final : public Pass {
public:
    FailingPass(PassManifest manifest, std::vector<CoverageItem> items)
        : manifest_(std::move(manifest)), items_(std::move(items)) {}
    PassManifest manifest() const override { return manifest_; }
    PassResult run(const PassView& view) override {
        (void)view;
        PassResult result;
        result.ok = false;
        result.coverage_items = items_;
        return result;
    }

private:
    PassManifest manifest_;
    std::vector<CoverageItem> items_;
};

PassManifest manager_manifest(const PassId& id, BarrierId barrier,
                              InputDomainId domain, ItemKind kind,
                              Owner owner) {
    PassManifest manifest;
    manifest.id = id;
    manifest.owner = owner;
    manifest.barrier = barrier;
    manifest.coverage.barrier = barrier;
    manifest.coverage.input_domains = {domain};
    CoverageObligation obligation;
    obligation.domain = domain;
    obligation.kinds = {kind};
    manifest.coverage.obligations = {obligation};
    manifest.coverage.drop_policy = DropPolicy::NoDrop;
    return manifest;
}

std::shared_ptr<const FunctionAnalysis> share_analysis(
    const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

bool analyze_bytes(const std::vector<u8>& bytes, guest_ea ea,
                   FunctionAnalysis* out) {
    Diagnostic diagnostic;
    return analyze_function(std::span<const u8>(bytes.data(), bytes.size()),
                            ea, out, &diagnostic);
}

age::engine::abi::GuestAbi make_simple_abi(
    age::engine::abi::RegSet writes) {
    using namespace age::engine::abi;
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = 0;
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(age::engine::abi::Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

age::engine::abi::GuestAbi make_reg_param_abi(
    age::engine::abi::Reg reg, age::engine::abi::RegSet writes) {
    using namespace age::engine::abi;
    GuestAbi abi = make_simple_abi(writes);
    GuestParam p;
    p.index = 0;
    p.cls = AbiClass::I32;
    p.size = 4;
    p.is_this = false;
    p.loc.kind = Location::Kind::Reg;
    p.loc.reg = reg;
    p.loc.reg_hi = age::engine::abi::Reg::NONE;
    p.loc.reg_width = 32;
    p.loc.size = 4;
    abi.params.push_back(p);
    abi.params_count = 1;
    return abi;
}

bool insert_table_entry(age::engine::abi::FunctionTable* table, guest_ea ea,
                        std::size_t length,
                        const age::engine::abi::GuestAbi& abi) {
    age::engine::ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = 0;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const age::engine::abi::CodeRange range{
        ea, static_cast<guest_ea>(ea + length), 1,
        age::engine::abi::RangeRole::NormalBody};
    return table->insert(root, abi, range, nullptr);
}

// Full valid FunctionEntry + analysis for the test-only observed generation
// wrapper (same fixture shape as m1b_regression: simple immediate write, and
// the unclaimed-body-push P7 support_failure fixture).
bool run_observed_fixture(const std::vector<u8>& code, guest_ea ea,
                          ObservedGenerationResult* observed,
                          bool reg_param_eax = false,
                          const GenerateInputs& inputs = GenerateInputs{}) {
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, ea, &analysis)) {
        return false;
    }
    const AbiFacts facts = abi_facts_from_analysis(analysis);
    age::engine::abi::FunctionTable table;
    const age::engine::abi::GuestAbi abi =
        reg_param_eax
            ? make_reg_param_abi(age::engine::abi::Reg::EAX,
                                 facts.exit_writes)
            : make_simple_abi(facts.exit_writes);
    if (!insert_table_entry(&table, ea, code.size(), abi)) {
        return false;
    }
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(ea);
    if (entry == nullptr) {
        return false;
    }
    return observe_generate_function(*entry, analysis, inputs, observed);
}

void test_failed_pass_h5() {
    const std::vector<u8> simple = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea fn = 0x71000000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(simple, fn, &analysis)) {
        CHECK(false);
        return;
    }
    // B2 early failure: declared domain enumerated before run, all items
    // uncommitted Unaccounted(PassFailed), ledger untouched.
    {
        PipelineInputs inputs;
        inputs.machine = share_analysis(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<FailingPass>(
            manager_manifest("T.FailB2", BarrierId::B2_MachineToAction,
                             InputDomainId::B2_FunctionMachineInstructions,
                             ItemKind::MachineInstruction, Owner::Module03),
            std::vector<CoverageItem>{}));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.size() == 1);
        if (run.executions.size() == 1) {
            const PassExecution& execution = run.executions[0];
            CHECK(!execution.committed);
            CHECK(execution.declared_domain.has_value());
            if (execution.declared_domain.has_value()) {
                CHECK(execution.declared_domain->barrier ==
                      BarrierId::B2_MachineToAction);
                CHECK(!execution.declared_domain->items.empty());
                CHECK(execution.uncommitted_items.size() ==
                      execution.declared_domain->items.size());
                for (const CoverageItem& item : execution.uncommitted_items) {
                    CHECK(item.disposition ==
                          CoverageDisposition::Unaccounted);
                    CHECK(item.reason == UnaccountedReason::PassFailed);
                    CHECK(item.owner != Owner::Unknown);
                }
            }
        }
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    // B4 failure after a successful P1: declared CallActions domain retained.
    const std::vector<u8> with_call = {0x55, 0x8B, 0xEC, 0xE8,
                                       0x02, 0x00, 0x00, 0x00, 0x5D, 0xC3};
    const guest_ea call_fn = 0x71010000u;
    FunctionAnalysis call_analysis;
    if (!analyze_bytes(with_call, call_fn, &call_analysis)) {
        CHECK(false);
        return;
    }
    {
        PipelineInputs inputs;
        inputs.machine = share_analysis(call_analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<P1MachineToActionPass>());
        manager.add_pass(std::make_unique<FailingPass>(
            manager_manifest("T.FailB4", BarrierId::B4_CallSiteAndPlan,
                             InputDomainId::B4_CallActions,
                             ItemKind::ActionNode, Owner::Module03),
            std::vector<CoverageItem>{}));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.size() == 2);
        if (run.executions.size() == 2) {
            const PassExecution& execution = run.executions[1];
            CHECK(execution.declared_domain.has_value());
            if (execution.declared_domain.has_value()) {
                CHECK(execution.declared_domain->barrier ==
                      BarrierId::B4_CallSiteAndPlan);
                CHECK(execution.declared_domain->id ==
                      InputDomainId::B4_CallActions);
                CHECK(!execution.declared_domain->items.empty());
                CHECK(execution.uncommitted_items.size() ==
                      execution.declared_domain->items.size());
                for (const CoverageItem& item : execution.uncommitted_items) {
                    CHECK(item.disposition ==
                          CoverageDisposition::Unaccounted);
                    CHECK(item.reason == UnaccountedReason::PassFailed);
                    CHECK(item.owner == Owner::Module03);
                }
            }
            CHECK(run.executions[0].committed);
        }
        CHECK(manager.ledger()
                  .entries(BarrierId::B4_CallSiteAndPlan)
                  .empty());
    }
    // Pass-reported partial items stay visible as uncommitted, with the
    // missing declared items computed by the manager as PassFailed.
    {
        PipelineInputs inputs;
        inputs.machine = share_analysis(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<P1MachineToActionPass>());
        manager.add_pass(std::make_unique<FailingPass>(
            manager_manifest("T.FailB5", BarrierId::B5_ActionToOutput,
                             InputDomainId::B5_LowerableActions,
                             ItemKind::ActionNode, Owner::Module03),
            std::vector<CoverageItem>{}));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.size() == 2);
        if (run.executions.size() == 2) {
            const PassExecution& execution = run.executions[1];
            CHECK(execution.declared_domain.has_value());
            CHECK(!execution.uncommitted_items.empty());
            for (const CoverageItem& item : execution.uncommitted_items) {
                CHECK(item.owner == Owner::Module03);
            }
        }
    }
    // Unaccounted append requires a concrete owner (M5).
    {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        InputDomain domain;
        domain.barrier = BarrierId::B2_MachineToAction;
        domain.id = InputDomainId::B2_FunctionMachineInstructions;
        domain.mode = BarrierDomainMode::Full;
        ItemId item = make_b2_item(fn, 0x71000000u);
        domain.items = {item};
        CHECK(ledger.declare_domain(domain, &diagnostics));
        CHECK(!ledger.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item},
            UnaccountedReason::PassFailed, Owner::Unknown, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        CHECK(ledger.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item},
            UnaccountedReason::PassFailed, Owner::Module03, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).front().owner ==
              Owner::Module03);
    }
}

void test_gap_and_item_id_text() {
    GapKey a;
    a.barrier = BarrierId::B6_OutputToText;
    a.item.barrier = BarrierId::B6_OutputToText;
    a.item.kind = ItemKind::OutNode;
    a.item.function_ea = 0x1234u;
    a.item.source_ea = 0x5678u;
    a.item.ordinal = 7;
    a.item.path = "fn.body[0];x:y";
    a.reason = GapReason::FrontendInventoryNotImplemented;
    a.target_slice = "M3b;z:w";
    GapKey b = a;
    b.item.path = "fn.body[0]";
    b.target_slice = "x:y;M3b;z:w";
    const std::string text_a = gap_id_text(GapId{a});
    const std::string text_b = gap_id_text(GapId{b});
    CHECK(text_a != text_b);
    CHECK(gap_id_text(GapId{a}) == text_a);
    CHECK(text_a.rfind("gapv1;b=B6;ib=B6;k=OutNode;fn=0000000000001234;"
                       "src=0000000000005678;ord=7;plen=",
                       0) == 0);
    CHECK(text_a.find(";r=FrontendInventoryNotImplemented;tlen=7:M3b;z:w") !=
          std::string::npos);
    CHECK(text_b.find(";plen=10:fn.body[0];r=") != std::string::npos);
    CHECK(text_b.find(";tlen=11:x:y;M3b;z:w") != std::string::npos);
    // Length-prefixed fields are disjoint even when the raw suffix collides.
    GapKey c = a;
    c.item.path = "x";
    c.target_slice = "y";
    GapKey d = a;
    d.item.path = "x;y";
    d.target_slice = "";
    CHECK(gap_id_text(GapId{c}) != gap_id_text(GapId{d}));
    CHECK(item_id_text(a.item).find(";plen=14:fn.body[0];x:y") !=
          std::string::npos);
    CHECK(item_id_text(a.item) != item_id_text(b.item));
    // Stable sorting by text.
    std::vector<std::string> texts = {text_b, text_a};
    std::sort(texts.begin(), texts.end());
    CHECK(texts[0] <= texts[1]);
}

PassExecution failed_execution(BarrierId barrier, InputDomainId domain,
                               const std::vector<ItemId>& items,
                               const PassId& pass, UnaccountedReason reason,
                               guest_ea function_ea = 0) {
    PassExecution execution;
    execution.pass = pass;
    execution.function_ea =
        function_ea != 0
            ? function_ea
            : (items.empty() ? 0 : items.front().function_ea);
    execution.committed = false;
    execution.report.manifest.id = pass;
    execution.report.manifest.barrier = barrier;
    execution.report.manifest.owner = Owner::Module03;
    execution.report.ok = false;
    execution.declared_domain = InputDomain{barrier, domain,
                                            BarrierDomainMode::Full, items};
    for (const ItemId& item : items) {
        CoverageItem coverage;
        coverage.barrier = barrier;
        coverage.item = item;
        coverage.kind = item.kind;
        coverage.disposition = CoverageDisposition::Unaccounted;
        coverage.reason = reason;
        coverage.owner = Owner::Module03;
        execution.uncommitted_items.push_back(coverage);
    }
    execution.report.coverage_items = execution.uncommitted_items;
    PassDiagnostic diagnostic;
    diagnostic.code = "test." + pass;
    diagnostic.pass = pass;
    execution.report.diagnostics.push_back(diagnostic);
    execution.validation_diagnostics.push_back(diagnostic);
    return execution;
}

PassExecution success_execution(BarrierId barrier, InputDomainId domain,
                                guest_ea function_ea, const PassId& pass) {
    PassExecution execution;
    execution.pass = pass;
    execution.function_ea = function_ea;
    execution.committed = true;
    execution.report.manifest.id = pass;
    execution.report.manifest.barrier = barrier;
    execution.report.manifest.owner = Owner::Module03;
    execution.report.ok = true;
    execution.declared_domain =
        InputDomain{barrier, domain, BarrierDomainMode::Full, {}};
    return execution;
}

void test_sidecar_schema_and_m2() {
    const guest_ea root1 = 0x20001000u;
    const guest_ea root2 = 0x20002000u;
    BarrierLedger root_ledger;
    std::vector<PassDiagnostic> diagnostics;
    const std::vector<guest_ea> sidecar_roots = {root1, root2};
    const std::vector<RootFrontendObservation> sidecar_observations = {
        {root1, false, 0}, {root2, true, 0}};
    CHECK(root_ledger.commit_root_candidate_batch(
        make_frontend_candidate_batch(sidecar_roots), &diagnostics));
    CHECK(root_ledger.commit_root_diagnostic_batch(
        make_frontend_inventory_batch(sidecar_observations), &diagnostics));
    CHECK(root_ledger.mark_barrier_not_applicable(
        BarrierId::B3_PrimitiveToComposite, "no P2/Composite", &diagnostics));
    CHECK(root_ledger.mark_barrier_not_applicable(
        BarrierId::B7_ModuleData, "no ModuleData", &diagnostics));

    // Pass1 B2 authority (both roots).
    BarrierLedger b2_ledger;
    const ItemId b2_item1 = make_b2_item(root1, 0x20001100u);
    const ItemId b2_item2 = make_b2_item(root2, 0x20002100u);
    append_transformed_action_domain(
        &b2_ledger, BarrierId::B2_MachineToAction,
        InputDomainId::B2_FunctionMachineInstructions, {b2_item1, b2_item2},
        kPassP1MachineToAction, Owner::Module03, true);

    // Writer success trace for root1.
    out::Function fn = make_traced_function();
    out::RenderedFunction rendered;
    out::WriterError writer_error;
    WriterTrace writer_trace;
    CHECK(out::write_function(fn, &rendered, &writer_error, &writer_trace));
    // Writer failure trace for root2.
    out::Function reserved = make_reserved_function();
    out::RenderedFunction reserved_out;
    out::WriterError reserved_error;
    WriterTrace failed_trace;
    CHECK(!out::write_function(reserved, &reserved_out, &reserved_error,
                               &failed_trace));

    // Pass2 generation ledger for root1: B4/B5 entries + B6 committed batch.
    // It intentionally also contains a B2 entry (pass2 B2 must be filtered).
    BarrierLedger gen1;
    const ItemId b4_item1 = make_action_item(
        BarrierId::B4_CallSiteAndPlan, root1, 0x20001200u);
    append_transformed_action_domain(
        &gen1, BarrierId::B4_CallSiteAndPlan, InputDomainId::B4_CallActions,
        {b4_item1}, kPassP4CallResolution, Owner::Module03, true);
    const ItemId b5_item1 = make_action_item(
        BarrierId::B5_ActionToOutput, root1, 0x20001300u);
    append_transformed_action_domain(
        &gen1, BarrierId::B5_ActionToOutput,
        InputDomainId::B5_LowerableActions, {b5_item1},
        kPassP6HelperSelection, Owner::Module03, true);
    append_transformed_action_domain(
        &gen1, BarrierId::B2_MachineToAction,
        InputDomainId::B2_FunctionMachineInstructions, {b2_item1},
        kPassP1MachineToAction, Owner::Module03, true);
    commit_b6_from_trace(&gen1, root1, writer_trace);

    SidecarGenerationObservation gen1_observation;
    gen1_observation.root_ea = root1;
    gen1_observation.function_ea = root1;
    gen1_observation.ledger = snapshot_ledger(gen1);
    gen1_observation.has_writer = true;
    gen1_observation.writer_success = true;
    gen1_observation.writer_trace = writer_trace;
    gen1_observation.writer_pass = kStageP8OutWriter;

    // Pass2 generation observation for root2: failed B4 and failed writer.
    const ItemId b4_item2 = make_action_item(
        BarrierId::B4_CallSiteAndPlan, root2, 0x20002200u);
    SidecarGenerationObservation gen2_observation;
    gen2_observation.root_ea = root2;
    gen2_observation.function_ea = root2;
    gen2_observation.executions.push_back(failed_execution(
        BarrierId::B4_CallSiteAndPlan, InputDomainId::B4_CallActions,
        {b4_item2}, kPassP4CallResolution, UnaccountedReason::PassFailed));
    gen2_observation.executions.push_back(failed_execution(
        BarrierId::B6_OutputToText, InputDomainId::B6_OutNodes,
        out_node_items_from_paths(root2, failed_trace.declared_paths),
        kStageP8OutWriter, UnaccountedReason::OutputWriterFailed));
    gen2_observation.has_writer = true;
    gen2_observation.writer_success = false;
    gen2_observation.writer_trace = failed_trace;
    gen2_observation.writer_error_code = "UnsupportedNode";
    gen2_observation.writer_pass = kStageP8OutWriter;
    gen2_observation.writer_uncommitted_items =
        make_output_writer_failed_items(root2,
                                        failed_trace.declared_paths);

    BarrierSidecarInput input;
    input.inputs.asset_sha256 = "asset-sha";
    input.inputs.asset_size_bytes = 123;
    input.inputs.module_id = 0xFFFFu;
    input.inputs.module_id_role = "test-fixture";
    input.inputs.extent_other_entries = "all-closure-roots-except-self";
    input.inputs.non_normal_windows = "none";
    input.inputs.ecx_role = "facts-auto";
    input.inputs.frame_plan = "none";
    input.inputs.eh_emit_plan = "none";
    input.inputs.function_table =
        "local-abi-index/non-product/no-extents/no-manifest";
    input.inputs.closure_total_lines = 10;
    input.inputs.closure_comment_lines = 2;
    input.inputs.closure_blank_lines = 1;
    input.inputs.closure_data_lines = 0;
    input.inputs.closure_unique_roots = 2;
    input.inputs.closure_sha256 = "closure-sha";
    input.inputs.closure_tag_counts = {1, 1, 0, 0};
    input.root_ledger = snapshot_ledger(root_ledger);
    input.b2_ledger = snapshot_ledger(b2_ledger);
    input.roots = {{root1, "pe-entry", "generated"},
                   {root2, "call-target", "analyze_failed"}};
    input.generations = {gen1_observation, gen2_observation};

    std::string json_a;
    std::string error;
    CHECK(serialize_barrier_sidecar(input, &json_a, &error));
    if (!error.empty()) {
        std::fprintf(stderr, "sidecar error: %s\n", error.c_str());
    }
    std::string json_b;
    CHECK(serialize_barrier_sidecar(input, &json_b, &error));
    CHECK(json_a == json_b);
    CHECK(json_a.rfind("{\n  \"schema\": "
                       "\"age-engine-barrier-coverage/1\",\n",
                       0) == 0);

    // Top-level key order (indent-2 keys, so nested names like input_items
    // cannot alias the top-level "items" key).
    const std::vector<std::string> top_keys = {
        "\n  \"schema\":", "\n  \"inputs\":", "\n  \"barriers\":",
        "\n  \"items\":", "\n  \"drops\":", "\n  \"known_gaps\":",
        "\n  \"unaccounted\":", "\n  \"data\":", "\n  \"projections\":",
        "\n  \"histograms\":"};
    std::size_t previous = 0;
    for (const std::string& key : top_keys) {
        const std::size_t position = json_a.find(key);
        CHECK(position != std::string::npos);
        CHECK(position >= previous);
        previous = position;
    }
    // Barrier order and honest status.
    std::size_t previous_barrier = 0;
    for (const char* id : {"\"id\": \"B0\"", "\"id\": \"B1\"",
                           "\"id\": \"B2\"", "\"id\": \"B3\"",
                           "\"id\": \"B4\"", "\"id\": \"B5\"",
                           "\"id\": \"B6\"", "\"id\": \"B7\""}) {
        const std::size_t position = json_a.find(id);
        CHECK(position != std::string::npos);
        CHECK(position >= previous_barrier);
        previous_barrier = position;
    }
    CHECK(contains(json_a, "\"status\": \"not_applicable\""));
    CHECK(contains(json_a, "\"not_applicable_reason\": \"no P2/Composite\""));
    CHECK(contains(json_a, "\"not_applicable_reason\": \"no ModuleData\""));
    CHECK(contains(json_a, "\"domain_mode\": \"root_diagnostic_only\""));
    CHECK(contains(json_a, "\"id\": \"B6\""));
    CHECK(contains(json_a, "\"name\": \"B6\""));
    // Count fields exist and the same value is used for declared/input alias.
    CHECK(contains(json_a, "\"input_items\""));
    CHECK(contains(json_a, "\"declared_items\""));
    CHECK(contains(json_a, "\"committed_items\""));
    CHECK(contains(json_a, "\"uncommitted_items\""));
    CHECK(contains(json_a, "\"observed_items\""));
    CHECK(contains(json_a, "\"domain_complete\""));
    // H5/failed pass: declared domain retained as uncommitted Unaccounted.
    CHECK(contains(json_a, "\"ledger_state\": \"uncommitted\""));
    CHECK(contains(json_a, "\"reason_code\": \"PassFailed\""));
    CHECK(contains(json_a, "\"reason_code\": \"OutputWriterFailed\""));
    CHECK(contains(json_a,
                   "\"failed_pass\": {\"pass\": \"P4.CallResolution\""));
    CHECK(contains(json_a, "\"failed_pass\": {\"pass\": \"P8.OutWriter\""));
    // B1 obligations are spec-derived (not a second hard-coded list).
    CHECK(contains(json_a, "\"id\": \"B1.InstructionCandidates\""));
    CHECK(contains(json_a, "\"id\": \"B1.CfgIr\""));
    CHECK(contains(json_a, "\"id\": \"B1.FrontendAnalyzeFailedRoots\""));
    // F1 success root (root1) is outside the B1 root-failure domain: explicit
    // partial state, never a fake B1 not_reached/B0 gap.
    CHECK(contains(json_a,
                   "{\"id\": \"B1\", \"status\": \"computed\", "
                   "\"domain_mode\": \"root_diagnostic_only\", "
                   "\"execution_status\": \"partial\", \"status_reason\": "
                   "\"not_in_root_failure_domain\"}"));
    // B6 canonical path/TextRange committed on root1.
    CHECK(contains(json_a, "\"path\": \"fn.signature\""));
    CHECK(contains(json_a, "\"kind\": \"TextRange\""));
    CHECK(contains(json_a, "\"document\": \"declaration\""));
    CHECK(contains(json_a, "\"document\": \"definition\""));
    CHECK(contains(json_a, "plen="));
    CHECK(contains(json_a, "\"source\": {\"ea\": "));
    // M-2: root2 B5 not reached is attributed to the nearest upstream failure
    // B4 (not the universal B0 root gap).
    CHECK(contains(json_a,
                   "{\"id\": \"B5\", \"status\": \"not_reached\", "
                   "\"domain_mode\": \"not_enumerated\", \"execution_status\": "
                   "\"not_run\", \"upstream_gap\": {\"barrier\": \"B4\","));
    CHECK(contains(json_a, "\"upstream_gap\": {\"barrier\": \""));
    // No environment/time/path leaks; no Unknown owner.
    CHECK(!contains(json_a, "\"owner\": \"Unknown\""));
    CHECK(!contains(json_a, "timestamp"));
    CHECK(!contains(json_a, "elapsed"));
    CHECK(!contains(json_a, "E:/") && !contains(json_a, "E:\\\\"));
    CHECK(!contains(json_a, "pointer"));
    // M2: pass2 B2 entry is filtered; the pass1 B2 item is present once.
    CHECK(count_occurrences(json_a, item_id_text(b2_item1)) == 1);
    CHECK(count_occurrences(json_a, item_id_text(b2_item2)) == 1);
    // Old JSON schema projection kept as an auxiliary link.
    CHECK(contains(json_a,
                   "\"closure_coverage_json\": \"closure-coverage.json\""));
    CHECK(contains(json_a,
                   "\"closure_coverage_schema\": "
                   "\"age-engine-closure-coverage/1\""));

    // Structural rejections: duplicate committed item and Unknown owner.
    {
        BarrierSidecarInput duplicate = input;
        CHECK(!duplicate.b2_ledger.entries.empty());
        if (!duplicate.b2_ledger.entries.empty()) {
            duplicate.b2_ledger.entries.push_back(
                duplicate.b2_ledger.entries.front());
            std::string ignored;
            std::string fail_error;
            CHECK(!serialize_barrier_sidecar(duplicate, &ignored,
                                             &fail_error));
        }
    }
    {
        BarrierSidecarInput bad_owner = input;
        PassExecution execution;
        execution.pass = "T.BadOwner";
        execution.committed = false;
        execution.report.manifest.id = "T.BadOwner";
        execution.report.manifest.barrier = BarrierId::B4_CallSiteAndPlan;
        InputDomain domain;
        domain.barrier = BarrierId::B4_CallSiteAndPlan;
        domain.id = InputDomainId::B4_CallActions;
        domain.mode = BarrierDomainMode::Full;
        const ItemId item =
            make_action_item(BarrierId::B4_CallSiteAndPlan, root2,
                             0x20002999u);
        domain.items = {item};
        execution.declared_domain = domain;
        CoverageItem coverage;
        coverage.barrier = BarrierId::B4_CallSiteAndPlan;
        coverage.item = item;
        coverage.kind = ItemKind::ActionNode;
        coverage.disposition = CoverageDisposition::Unaccounted;
        coverage.reason = UnaccountedReason::PassFailed;
        coverage.owner = Owner::Unknown;
        execution.uncommitted_items.push_back(coverage);
        bad_owner.generations[1].executions.push_back(execution);
        std::string ignored;
        std::string fail_error;
        CHECK(!serialize_barrier_sidecar(bad_owner, &ignored, &fail_error));
    }
    {
        // B6 has no drop/known-gap path; a synthetic drop record must be
        // rejected by the serializer too.
        BarrierSidecarInput b6_drop = input;
        CoverageLedgerEntry entry;
        entry.barrier = BarrierId::B6_OutputToText;
        entry.item = make_out_node_item(root1, "fn.drop");
        entry.kind = ItemKind::OutNode;
        entry.disposition = CoverageDisposition::ExplicitDrop;
        entry.disposer = kStageP8OutWriter;
        entry.owner = Owner::Module03;
        DropDecision drop;
        drop.barrier = BarrierId::B6_OutputToText;
        drop.item = entry.item;
        drop.pass = kStageP8OutWriter;
        drop.reason = DropReason::Other;
        DropKey drop_key;
        drop_key.barrier = drop.barrier;
        drop_key.item = drop.item;
        drop_key.pass = drop.pass;
        drop_key.reason = drop.reason;
        drop.id = make_drop_id(drop_key);
        entry.drop = drop.id;
        entry.drop_decision = drop;
        entry.drop_lifetime = drop.lifetime;
        b6_drop.generations[0].ledger.entries.push_back(entry);
        std::string ignored;
        std::string fail_error;
        CHECK(!serialize_barrier_sidecar(b6_drop, &ignored, &fail_error));
    }
}

void test_sidecar_empty_domains_and_b2_failure() {
    const guest_ea root = 0x30001000u;
    std::vector<PassDiagnostic> diagnostics;
    BarrierLedger root_ledger;
    CHECK(root_ledger.commit_root_candidate_batch(
        make_frontend_candidate_batch(std::vector<guest_ea>{root}),
        &diagnostics));
    CHECK(root_ledger.mark_barrier_not_applicable(
        BarrierId::B3_PrimitiveToComposite, "no P2/Composite", &diagnostics));
    CHECK(root_ledger.mark_barrier_not_applicable(
        BarrierId::B7_ModuleData, "no ModuleData", &diagnostics));

    BarrierLedger b2_ledger;
    InputDomain b2_empty;
    b2_empty.barrier = BarrierId::B2_MachineToAction;
    b2_empty.id = InputDomainId::B2_FunctionMachineInstructions;
    b2_empty.mode = BarrierDomainMode::Full;
    CHECK(b2_ledger.declare_domain(b2_empty, &diagnostics));
    const std::vector<PassExecution> b2_executions = {
        success_execution(BarrierId::B2_MachineToAction,
                          InputDomainId::B2_FunctionMachineInstructions, root,
                          kPassP1MachineToAction)};

    BarrierLedger gen_ledger;
    InputDomain b4_empty;
    b4_empty.barrier = BarrierId::B4_CallSiteAndPlan;
    b4_empty.id = InputDomainId::B4_CallActions;
    b4_empty.mode = BarrierDomainMode::Full;
    CHECK(gen_ledger.declare_domain(b4_empty, &diagnostics));
    InputDomain b5_empty;
    b5_empty.barrier = BarrierId::B5_ActionToOutput;
    b5_empty.id = InputDomainId::B5_LowerableActions;
    b5_empty.mode = BarrierDomainMode::Full;
    CHECK(gen_ledger.declare_domain(b5_empty, &diagnostics));
    CHECK(gen_ledger.summary(BarrierId::B4_CallSiteAndPlan).status ==
          BarrierStatus::Computed);
    CHECK(gen_ledger.summary(BarrierId::B4_CallSiteAndPlan).domain_complete);
    CHECK(gen_ledger.summary(BarrierId::B5_ActionToOutput).status ==
          BarrierStatus::Computed);
    CHECK(gen_ledger.summary(BarrierId::B5_ActionToOutput).domain_complete);
    CHECK(b2_ledger.summary(BarrierId::B2_MachineToAction).status ==
          BarrierStatus::Computed);
    CHECK(b2_ledger.summary(BarrierId::B2_MachineToAction).domain_complete);

    SidecarGenerationObservation gen_observation;
    gen_observation.root_ea = root;
    gen_observation.function_ea = root;
    gen_observation.ledger = snapshot_ledger(gen_ledger);
    gen_observation.executions = {
        success_execution(BarrierId::B4_CallSiteAndPlan,
                          InputDomainId::B4_CallActions, root,
                          kPassP4CallResolution),
        success_execution(BarrierId::B5_ActionToOutput,
                          InputDomainId::B5_LowerableActions, root,
                          kPassP6HelperSelection)};

    const auto make_input = [&]() {
        BarrierSidecarInput input;
        input.inputs.asset_sha256 = "sha";
        input.inputs.module_id = 0xFFFFu;
        input.inputs.module_id_role = "test-fixture";
        input.inputs.closure_unique_roots = 1;
        input.inputs.closure_sha256 = "closure";
        input.root_ledger = snapshot_ledger(root_ledger);
        input.b2_ledger = snapshot_ledger(b2_ledger);
        input.b2_executions = b2_executions;
        input.roots = {{root, "pe-entry", "analyzed"}};
        input.generations = {gen_observation};
        return input;
    };

    // M-1: empty declared domains are Computed/complete (not not_reached).
    {
        const BarrierSidecarInput input = make_input();
        std::string json;
        std::string error;
        CHECK(serialize_barrier_sidecar(input, &json, &error));
        for (const char* id : {"B2", "B4", "B5"}) {
            const std::string object = global_barrier_substring(json, id);
            CHECK(!object.empty());
            CHECK(contains(object, "\"status\": \"computed\""));
            CHECK(contains(object, "\"execution_status\": \"complete\""));
            CHECK(contains(object, "\"input_items\": 0"));
            CHECK(contains(object, "\"declared_items\": 0"));
            CHECK(contains(object, "\"committed_items\": 0"));
            CHECK(contains(object, "\"uncommitted_items\": 0"));
            CHECK(contains(object, "\"domain_complete\": true"));
            CHECK(!contains(object, "\"upstream_gap\""));
        }
        // F1 succeeded (empty B2 execution) but B1 root-failure domain has no
        // item: explicit partial, never B1 not_reached/B0.
        const std::string b1 = global_barrier_substring(json, "B1");
        CHECK(contains(b1, "\"status\": \"computed\""));
        CHECK(contains(b1, "\"execution_status\": \"partial\""));
        CHECK(contains(b1, "\"status_reason\": \"not_in_root_failure_domain\""));
        CHECK(!contains(b1, "\"upstream_gap\""));
    }
    // M-1: an empty-domain failed execution is Computed/failed with failed_pass.
    {
        BarrierSidecarInput input = make_input();
        input.generations.clear();
        SidecarGenerationObservation failed;
        failed.root_ea = root;
        failed.function_ea = root;
        failed.executions = {failed_execution(
            BarrierId::B5_ActionToOutput, InputDomainId::B5_LowerableActions,
            {}, "T.EmptyFail", UnaccountedReason::PassFailed, root)};
        input.generations = {failed};
        std::string json;
        std::string error;
        CHECK(serialize_barrier_sidecar(input, &json, &error));
        const std::string b5 = global_barrier_substring(json, "B5");
        CHECK(contains(b5, "\"status\": \"computed\""));
        CHECK(contains(b5, "\"execution_status\": \"failed\""));
        CHECK(contains(b5, "\"failed_pass\": {\"pass\": \"T.EmptyFail\""));
        CHECK(contains(b5, "\"input_items\": 0"));
        CHECK(contains(b5, "\"committed_items\": 0"));
        CHECK(contains(b5, "\"uncommitted_items\": 0"));
        CHECK(contains(b5, "\"domain_complete\": false"));
    }
    // M-3/M-2: pass1 P1/B2 failure is retained in b2_executions and attributed
    // to B2; a later B4 is not_reached with upstream B2 (not B0).
    {
        BarrierSidecarInput input = make_input();
        input.b2_ledger = BarrierLedgerSnapshot{};
        input.b2_executions.clear();
        const ItemId b2_item = make_b2_item(root, 0x30001100u);
        input.b2_executions.push_back(failed_execution(
            BarrierId::B2_MachineToAction,
            InputDomainId::B2_FunctionMachineInstructions, {b2_item},
            kPassP1MachineToAction, UnaccountedReason::PassFailed, root));
        input.generations.clear();
        std::string json;
        std::string error;
        CHECK(serialize_barrier_sidecar(input, &json, &error));
        const std::string b2 = global_barrier_substring(json, "B2");
        CHECK(contains(b2, "\"status\": \"computed\""));
        CHECK(contains(b2, "\"execution_status\": \"failed\""));
        CHECK(contains(b2, "\"failed_pass\": {\"pass\": \"P1.MachineToAction\""));
        CHECK(contains(b2, "\"input_items\": 1"));
        CHECK(contains(b2, "\"committed_items\": 0"));
        CHECK(contains(b2, "\"uncommitted_items\": 1"));
        CHECK(contains(b2, "\"observed_items\": 1"));
        CHECK(contains(json, "\"ledger_state\": \"uncommitted\""));
        CHECK(contains(json, "\"reason_code\": \"PassFailed\""));
        CHECK(contains(json, item_id_text(b2_item)));
        CHECK(contains(json,
                       "{\"id\": \"B4\", \"status\": \"not_reached\", "
                       "\"domain_mode\": \"not_enumerated\", "
                       "\"execution_status\": \"not_run\", \"upstream_gap\": "
                       "{\"barrier\": \"B2\","));
        const std::string b1 = global_barrier_substring(json, "B1");
        CHECK(contains(b1, "\"execution_status\": \"partial\""));
        CHECK(contains(b1, "\"status_reason\": \"not_in_root_failure_domain\""));
    }
    // L-3: committed items without a declared InputDomain are rejected rather
    // than fabricating input_items/declared_items.
    {
        BarrierSidecarInput input = make_input();
        CoverageLedgerEntry entry;
        entry.barrier = BarrierId::B2_MachineToAction;
        entry.item = make_b2_item(root, 0x30001200u);
        entry.kind = ItemKind::MachineInstruction;
        entry.disposition = CoverageDisposition::Transformed;
        entry.disposer = kPassP1MachineToAction;
        entry.outputs.push_back(action::NodeId{1});
        entry.owner = Owner::Module03;
        input.b2_ledger = BarrierLedgerSnapshot{};
        input.b2_ledger.entries.push_back(entry);
        input.b2_executions.clear();
        input.generations.clear();
        std::string ignored;
        std::string fail_error;
        CHECK(!serialize_barrier_sidecar(input, &ignored, &fail_error));
    }
}

void test_wrapper_and_p7_b5() {
    // L-4 wrapper success: B6 owner batch is committed from the unique writer
    // trace and the observation snapshot is filled.
    const guest_ea success_ea = 0x32000000u;
    const std::vector<u8> simple = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                                    0x00, 0x00, 0x5D, 0xC3};
    ObservedGenerationResult success;
    CHECK(run_observed_fixture(simple, success_ea, &success));
    CHECK(success.generated);
    CHECK(success.result.outcome == GenerationOutcome::Generated);
    CHECK(!success.result.known_gap_fallback.has_value());
    CHECK(success.observation.manager_ok);
    CHECK(success.observation.writer_attempted);
    CHECK(success.observation.writer_ok);
    CHECK(success.observation.writer_trace.success);
    CHECK(!success.observation.writer_trace.ranges.empty());
    CHECK(success.observation.ledger
              .summary(BarrierId::B6_OutputToText)
              .domain_complete);
    CHECK(success.observation.ledger
              .entries(BarrierId::B6_OutputToText)
              .size() ==
          success.observation.writer_trace.declared_paths.size());
    bool saw_p7_commit = false;
    for (const PassExecution& execution : success.observation.executions) {
        if (execution.pass == kPassP7CppLowering) {
            saw_p7_commit = execution.committed && execution.report.ok;
        }
    }
    CHECK(saw_p7_commit);

    // M-4/L-4 wrapper failure: P7 fails on the P6 support_failure path.
    // P7 keeps barrier=None; observation-only attribution maps it to B5 via
    // BarrierSpec.pass_group, so B5 failed_pass and B6 not_reached/upstream
    // reflect P7 without changing the P7 pass manifest.
    const guest_ea fail_ea = 0x32001000u;
    const std::vector<u8> unclaimed = {
        0x55, 0x8B, 0xEC, 0x50, 0xB8, 0x01, 0x00, 0x00,
        0x00, 0x83, 0xC4, 0x04, 0x5D, 0xC3};
    ObservedGenerationResult failed;
    CHECK(!run_observed_fixture(unclaimed, fail_ea, &failed, true));
    CHECK(!failed.generated);
    CHECK(!failed.observation.writer_attempted);
    bool saw_p7_failure = false;
    for (const PassExecution& execution : failed.observation.executions) {
        if (execution.pass == kPassP7CppLowering) {
            saw_p7_failure = !execution.committed && !execution.report.ok &&
                             execution.function_ea == fail_ea;
        }
    }
    CHECK(saw_p7_failure);

    std::vector<PassDiagnostic> diagnostics;
    BarrierLedger root_ledger;
    CHECK(root_ledger.commit_root_candidate_batch(
        make_frontend_candidate_batch(std::vector<guest_ea>{fail_ea}),
        &diagnostics));
    CHECK(root_ledger.mark_barrier_not_applicable(
        BarrierId::B3_PrimitiveToComposite, "no P2/Composite", &diagnostics));
    CHECK(root_ledger.mark_barrier_not_applicable(
        BarrierId::B7_ModuleData, "no ModuleData", &diagnostics));
    BarrierSidecarInput input;
    input.inputs.asset_sha256 = "sha";
    input.inputs.module_id = 0xFFFFu;
    input.inputs.module_id_role = "test-fixture";
    input.inputs.closure_unique_roots = 1;
    input.inputs.closure_sha256 = "closure";
    input.root_ledger = snapshot_ledger(root_ledger);
    // The observed generation ledger's B2 entries are the test's pass1 B2
    // observation; generation B2 entries are filtered by the serializer.
    input.b2_ledger = snapshot_ledger(failed.observation.ledger);
    input.roots = {{fail_ea, "pe-entry", "generate_failed"}};
    SidecarGenerationObservation generation;
    generation.root_ea = fail_ea;
    generation.function_ea = fail_ea;
    generation.ledger = snapshot_ledger(failed.observation.ledger);
    generation.executions = failed.observation.executions;
    input.generations = {generation};
    std::string json;
    std::string error;
    CHECK(serialize_barrier_sidecar(input, &json, &error));
    const std::string b5 = global_barrier_substring(json, "B5");
    CHECK(contains(b5, "\"status\": \"computed\""));
    CHECK(contains(b5, "\"execution_status\": \"failed\""));
    CHECK(contains(b5, "\"failed_pass\": {\"pass\": \"P7.CppLowering\""));
    const std::string b6 = global_barrier_substring(json, "B6");
    CHECK(contains(b6, "\"status\": \"not_reached\""));
    CHECK(contains(b6, "\"upstream_gap\": {\"barrier\": \"B5\""));
    const std::string b1 = global_barrier_substring(json, "B1");
    CHECK(contains(b1, "\"status\": \"computed\""));
    CHECK(contains(b1, "\"execution_status\": \"partial\""));
    CHECK(contains(b1, "\"status_reason\": \"not_in_root_failure_domain\""));
}

// M3a-2a: explicit rules only fail explicitly (no marker / no termination
// output). The ledger KnownGap fallback/product_behavior/policy_id and the
// sidecar projection must agree for FailClosed/Unsupported/Abort/Trap rules
// and for the no-rule (None) path.
void test_m3a2a_fallback_policy_sidecar() {
    const guest_ea fail_ea = 0x32002000u;
    const std::vector<u8> unclaimed = {
        0x55, 0x8B, 0xEC, 0x50, 0xB8, 0x01, 0x00, 0x00,
        0x00, 0x83, 0xC4, 0x04, 0x5D, 0xC3};
    const auto known_gaps_section = [](const std::string& json) {
        const std::string begin = "\n  \"known_gaps\": [";
        const std::string end = "\n  \"unaccounted\":";
        const std::size_t begin_pos = json.find(begin);
        const std::size_t end_pos = json.find(end);
        if (begin_pos == std::string::npos ||
            end_pos == std::string::npos || end_pos <= begin_pos) {
            return std::string();
        }
        return json.substr(begin_pos, end_pos - begin_pos);
    };
    const auto serialize_failure =
        [&](const ObservedGenerationResult& failed, std::string* json) {
            std::vector<PassDiagnostic> diagnostics;
            BarrierLedger root_ledger;
            CHECK(root_ledger.commit_root_candidate_batch(
                make_frontend_candidate_batch(
                    std::vector<guest_ea>{fail_ea}),
                &diagnostics));
            CHECK(root_ledger.mark_barrier_not_applicable(
                BarrierId::B3_PrimitiveToComposite, "no P2/Composite",
                &diagnostics));
            CHECK(root_ledger.mark_barrier_not_applicable(
                BarrierId::B7_ModuleData, "no ModuleData", &diagnostics));
            BarrierSidecarInput input;
            input.inputs.asset_sha256 = "sha";
            input.inputs.module_id = 0xFFFFu;
            input.inputs.module_id_role = "test-fixture";
            input.inputs.closure_unique_roots = 1;
            input.inputs.closure_sha256 = "closure";
            input.root_ledger = snapshot_ledger(root_ledger);
            input.b2_ledger = snapshot_ledger(failed.observation.ledger);
            input.roots = {{fail_ea, "pe-entry", "generate_failed"}};
            SidecarGenerationObservation generation;
            generation.root_ea = fail_ea;
            generation.function_ea = fail_ea;
            generation.ledger = snapshot_ledger(failed.observation.ledger);
            generation.executions = failed.observation.executions;
            input.generations = {generation};
            std::string error;
            return serialize_barrier_sidecar(input, json, &error);
        };
    for (const GapFallback requested :
         {GapFallback::FailClosed, GapFallback::Unsupported,
          GapFallback::Abort, GapFallback::Trap}) {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = requested == GapFallback::FailClosed    ? 12u
                          : requested == GapFallback::Unsupported ? 13u
                          : requested == GapFallback::Abort       ? 14u
                                                                  : 15u;
        GenerationFallbackRule rule;
        rule.reason = GapReason::ActionLoweringNotImplemented;
        rule.owner = Owner::Module03;
        rule.target_slice = "M5/current-support";
        rule.policy = PolicyId::M1aDefault;
        rule.fallback = requested;
        rule.proof = EffectProof{
            requested == GapFallback::FailClosed
                ? EffectProofKind::FailClosed
                : (requested == GapFallback::Unsupported
                       ? EffectProofKind::UnsupportedProof
                       : EffectProofKind::SafetyProof),
            requested == GapFallback::Abort || requested == GapFallback::Trap
                ? "owner safety proof"
                : "owner policy proof"};
        policy.rules.push_back(rule);
        GenerateInputs inputs;
        inputs.fallback_policy = policy;
        ObservedGenerationResult failed;
        CHECK(!run_observed_fixture(unclaimed, fail_ea, &failed, true,
                                    inputs));
        CHECK(!failed.generated);
        CHECK(!failed.observation.writer_attempted);
        const GapFallback recorded =
            requested == GapFallback::FailClosed ? GapFallback::FailClosed
                                                 : GapFallback::Unsupported;
        const EffectProofKind recorded_proof =
            recorded == GapFallback::FailClosed ? EffectProofKind::FailClosed
                                                : EffectProofKind::UnsupportedProof;
        const auto gaps = failed.observation.ledger.known_gaps();
        CHECK(!gaps.empty());
        for (const KnownGap& gap : gaps) {
            CHECK(gap.fallback == recorded);
            CHECK(gap.product_behavior == recorded);
            CHECK(gap.fallback != GapFallback::Abort);
            CHECK(gap.fallback != GapFallback::Trap);
            CHECK(gap.effect_proof.kind == recorded_proof);
            if (requested == GapFallback::Abort ||
                requested == GapFallback::Trap) {
                CHECK(gap.effect_proof.detail.find("07/12") !=
                      std::string::npos);
                CHECK(gap.effect_proof.detail.find("owner safety proof") !=
                      std::string::npos);
            } else {
                CHECK(gap.effect_proof.detail == "owner policy proof");
            }
            CHECK(gap.policy == PolicyId::M1aDefault);
        }
        std::string json;
        CHECK(serialize_failure(failed, &json));
        const std::string gap_json = known_gaps_section(json);
        CHECK(!gap_json.empty());
        CHECK(contains(gap_json, "\"fallback\": \"" +
                                     std::string(gap_fallback_name(recorded)) + "\""));
        CHECK(contains(gap_json, "\"product_behavior\": \"" +
                                     std::string(gap_fallback_name(recorded)) + "\""));
        CHECK(contains(gap_json, "\"policy_id\": \"M1aDefault\""));
        CHECK(!contains(gap_json, "\"fallback\": \"Abort\""));
        CHECK(!contains(gap_json, "\"fallback\": \"Trap\""));
        CHECK(!contains(gap_json, "\"product_behavior\": \"Abort\""));
        CHECK(!contains(gap_json, "\"product_behavior\": \"Trap\""));
    }
    // No matching rule (default empty policy): no policy provenance is
    // fabricated; the sidecar must project policy_id None and the old
    // Unsupported KnownGap.
    {
        ObservedGenerationResult failed;
        CHECK(!run_observed_fixture(unclaimed, fail_ea, &failed, true));
        CHECK(!failed.generated);
        const auto gaps = failed.observation.ledger.known_gaps();
        CHECK(!gaps.empty());
        for (const KnownGap& gap : gaps) {
            CHECK(gap.fallback == GapFallback::Unsupported);
            CHECK(gap.product_behavior == ProductBehavior::Unsupported);
            CHECK(gap.policy == PolicyId::None);
        }
        std::string json;
        CHECK(serialize_failure(failed, &json));
        const std::string gap_json = known_gaps_section(json);
        CHECK(!gap_json.empty());
        CHECK(contains(gap_json, "\"fallback\": \"Unsupported\""));
        CHECK(contains(gap_json, "\"policy_id\": \"None\""));
        CHECK(!contains(gap_json, "\"policy_id\": \"M1aDefault\""));
    }
}

void test_m15_static_guard() {
    std::string ledger_source;
    std::string sidecar_source;
    std::string pipeline_source;
    CHECK(read_text_file(
        std::string(AGE_ENGINE_SOURCE_DIR) +
            "/src/codegen/barrier_ledger.cpp",
        &ledger_source));
    CHECK(read_text_file(
        std::string(AGE_ENGINE_SOURCE_DIR) +
            "/src/codegen/barrier_sidecar.cpp",
        &sidecar_source));
    CHECK(read_text_file(
        std::string(AGE_ENGINE_SOURCE_DIR) +
            "/src/codegen/pass_pipeline.cpp",
        &pipeline_source));
    if (ledger_source.empty() || sidecar_source.empty() ||
        pipeline_source.empty()) {
        return;
    }
    CHECK(count_occurrences(ledger_source,
                            "const BarrierSpec kBarrierSpecs[] = {") == 1);
    CHECK(!contains(ledger_source, "barrier_mode_valid"));
    CHECK(!contains(sidecar_source, "barrier_mode_valid"));
    CHECK(!contains(pipeline_source, "barrier_mode_valid"));
    CHECK(contains(pipeline_source, "barrier_for_input_domain("));
    CHECK(contains(pipeline_source, "spec->uses_action_outputs"));
    CHECK(contains(sidecar_source, "barrier_specs()"));
    CHECK(contains(sidecar_source, "spec->extra_domains"));
    CHECK(!contains(sidecar_source, "ids = {InputDomainId::B1"));
}

void test_old_json_static_compatibility() {
    CHECK(barrier_sidecar_path_for_legacy_json(
              "out/coverage/closure-coverage.json") ==
          "out/coverage/closure-barrier-coverage.json");
    CHECK(barrier_sidecar_path_for_legacy_json("custom-name.json") ==
          "closure-barrier-coverage.json");
    CHECK(std::string(kBarrierCoverageSidecarFileName) ==
          "closure-barrier-coverage.json");
    std::string source;
    const std::string path =
        std::string(AGE_ENGINE_SOURCE_DIR) + "/tests/coverage_probe.cpp";
    CHECK(read_text_file(path, &source));
    if (source.empty()) {
        return;
    }
    CHECK(contains(source, "age-engine-closure-coverage/1"));
    CHECK(contains(source, "\"extent_hard_fail\""));
    CHECK(contains(source, "\"extent_incomplete\""));
    CHECK(contains(source, "\"analyze_failed\""));
    CHECK(contains(source, "\"abi_failed\""));
    CHECK(contains(source, "\"call_plan_failed\""));
    CHECK(contains(source, "\"generate_failed\""));
    CHECK(contains(source, "\"measurement_failed\""));
    CHECK(contains(source, "\"generated\""));
    CHECK(!contains(source, "generated_with_known_gap"));
    CHECK(contains(source, "serialize_report("));
    CHECK(contains(source, "verify_report_invariants("));
}

abi::CodeRange frontend_normal_range(guest_ea begin, guest_ea end) {
    abi::CodeRange range;
    range.begin = begin;
    range.end = end;
    range.role = abi::RangeRole::NormalBody;
    return range;
}

const FrontendCandidateObservation* find_frontend_observation(
    const FrontendInventoryResult& result, FrontendBarrier barrier,
    FrontendCandidateKind kind, guest_ea source_ea) {
    for (const FrontendCandidateObservation& observation :
         result.observations) {
        if (observation.barrier == barrier && observation.kind == kind &&
            observation.source_ea == source_ea) {
            return &observation;
        }
    }
    return nullptr;
}

const CoverageLedgerEntry* find_ledger_entry(const BarrierLedger& ledger,
                                             BarrierId barrier,
                                             const ItemId& item) {
    for (const CoverageLedgerEntry& entry : ledger.entries(barrier)) {
        if (entry.item == item) {
            return &entry;
        }
    }
    return nullptr;
}

void test_m3b2_inventory_native_scan() {
    const guest_ea fn = 0x62001000u;
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
    FunctionAnalysis analysis;
    CHECK(analyze_bytes(code, fn, &analysis));
    std::vector<abi::CodeRange> ranges = {
        frontend_normal_range(fn, static_cast<guest_ea>(fn + code.size()))};
    FunctionAnalysisOptions options;
    options.normal_ranges = ranges;
    FrontendInventoryInput input;
    input.function_ea = fn;
    input.code = std::span<const u8>(code.data(), code.size());
    input.windows = options;
    FrontendInventoryResult result;
    CHECK(run_frontend_inventory(input, &result));
    CHECK(result.ok);
    CHECK(result.diagnostics.empty());
    std::size_t function_candidates = 0;
    std::size_t code_candidates = 0;
    std::size_t instruction_candidates = 0;
    std::vector<std::pair<guest_ea, u16>> instruction_pairs;
    for (const FrontendCandidateObservation& observation :
         result.observations) {
        if (observation.barrier == FrontendBarrier::B0 &&
            observation.kind == FrontendCandidateKind::FunctionCandidate) {
            ++function_candidates;
            CHECK(observation.assessment ==
                  FrontendAssessment::TransformedCandidate);
            CHECK(observation.function_ea == fn);
            CHECK(observation.source_ea == fn);
        } else if (observation.barrier == FrontendBarrier::B0 &&
                   observation.kind ==
                       FrontendCandidateKind::CodeCandidate) {
            ++code_candidates;
            CHECK(observation.assessment ==
                  FrontendAssessment::TransformedCandidate);
        } else if (observation.barrier == FrontendBarrier::B1 &&
                   observation.kind ==
                       FrontendCandidateKind::InstructionCandidate) {
            ++instruction_candidates;
            CHECK(observation.assessment ==
                  FrontendAssessment::TransformedCandidate);
            instruction_pairs.emplace_back(observation.source_ea,
                                           observation.length);
        } else {
            CHECK(false);
        }
    }
    CHECK(function_candidates == 1);
    CHECK(code_candidates == analysis.insns.size());
    CHECK(instruction_candidates == analysis.insns.size());
    CHECK(instruction_pairs.size() == analysis.insns.size());
    if (instruction_pairs.size() == analysis.insns.size()) {
        for (std::size_t i = 0; i < instruction_pairs.size(); ++i) {
            CHECK(instruction_pairs[i].first == analysis.insns[i].insn.ea);
            CHECK(instruction_pairs[i].second ==
                  analysis.insns[i].insn.length);
        }
    }
    // Preconditions/window failures stay native diagnostics, never candidates.
    CHECK(!run_frontend_inventory(input, nullptr));
    FrontendInventoryInput zero = input;
    zero.function_ea = 0;
    FrontendInventoryResult bad;
    CHECK(!run_frontend_inventory(zero, &bad));
    CHECK(!bad.ok && !bad.diagnostics.empty());
    if (!bad.diagnostics.empty()) {
        CHECK(!bad.diagnostics.front().stage.has_value());
    }
    FrontendInventoryInput empty_code = input;
    empty_code.code = {};
    CHECK(!run_frontend_inventory(empty_code, &bad));
    CHECK(!bad.ok && !bad.diagnostics.empty());
    if (!bad.diagnostics.empty()) {
        CHECK(!bad.diagnostics.front().stage.has_value());
    }
    FrontendInventoryInput no_windows = input;
    no_windows.windows = FunctionAnalysisOptions{};
    CHECK(!run_frontend_inventory(no_windows, &bad));
    CHECK(!bad.ok);
    CHECK(!bad.diagnostics.empty());
    if (!bad.diagnostics.empty()) {
        CHECK(bad.diagnostics.front().stage.has_value() &&
              *bad.diagnostics.front().stage == FrontendStage::Windows);
    }
}

void test_m3b2_inventory_evidence_and_observer() {
    // Two normal windows with a 4-byte gap. Named F0/01 evidence drops two gap
    // segments; the remaining gap byte stays native Unresolved (owner computes
    // Unaccounted). Unknown-owner evidence is not actionable.
    const guest_ea fn = 0x62002000u;
    const std::vector<u8> code = {0x55, 0xCC, 0xCC, 0xCC, 0xCC, 0x5D, 0xC3};
    std::vector<abi::CodeRange> ranges = {
        frontend_normal_range(fn, static_cast<guest_ea>(fn + 1)),
        frontend_normal_range(static_cast<guest_ea>(fn + 5),
                              static_cast<guest_ea>(fn + 7))};
    FunctionAnalysisOptions options;
    options.normal_ranges = ranges;
    std::vector<FrontendPolicyEvidence> evidence = {
        {FrontendPolicy::Padding, FrontendOwner::Module01,
         static_cast<guest_ea>(fn + 1), static_cast<guest_ea>(fn + 3),
         "padding bytes", "no guest-visible effect"},
        {FrontendPolicy::WindowExclusion, FrontendOwner::Module03,
         static_cast<guest_ea>(fn + 3), static_cast<guest_ea>(fn + 4),
         "window gap", "F0 window exclusion rule"},
        {FrontendPolicy::Padding, FrontendOwner::Unknown,
         static_cast<guest_ea>(fn + 4), static_cast<guest_ea>(fn + 5),
         "unknown owner evidence", "missing proof"},
    };
    FrontendInventoryInput input;
    input.function_ea = fn;
    input.code = std::span<const u8>(code.data(), code.size());
    input.windows = options;
    input.evidence = evidence;
    FrontendInventoryResult result;
    CHECK(run_frontend_inventory(input, &result));
    CHECK(result.ok);
    const auto* padding_drop = find_frontend_observation(
        result, FrontendBarrier::B0, FrontendCandidateKind::CodeCandidate,
        static_cast<guest_ea>(fn + 1));
    CHECK(padding_drop != nullptr);
    if (padding_drop != nullptr) {
        CHECK(padding_drop->assessment ==
              FrontendAssessment::PolicyDropCandidate);
        CHECK(padding_drop->policy == FrontendPolicy::Padding);
        CHECK(padding_drop->owner == FrontendOwner::Module01);
        CHECK(padding_drop->reason == FrontendReason::Padding);
        CHECK(!padding_drop->evidence_detail.empty());
        CHECK(!padding_drop->proof.empty());
    }
    const auto* window_drop = find_frontend_observation(
        result, FrontendBarrier::B0, FrontendCandidateKind::CodeCandidate,
        static_cast<guest_ea>(fn + 3));
    CHECK(window_drop != nullptr);
    if (window_drop != nullptr) {
        CHECK(window_drop->assessment ==
              FrontendAssessment::PolicyDropCandidate);
        CHECK(window_drop->policy == FrontendPolicy::WindowExclusion);
        CHECK(window_drop->owner == FrontendOwner::Module03);
    }
    const auto* unresolved_gap = find_frontend_observation(
        result, FrontendBarrier::B0, FrontendCandidateKind::CodeCandidate,
        static_cast<guest_ea>(fn + 4));
    CHECK(unresolved_gap != nullptr);
    if (unresolved_gap != nullptr) {
        CHECK(unresolved_gap->assessment == FrontendAssessment::Unresolved);
        CHECK(unresolved_gap->reason == FrontendReason::WindowExclusion);
    }
    // Gap bytes never become B1 instruction candidates.
    for (guest_ea ea :
         {static_cast<guest_ea>(fn + 1), static_cast<guest_ea>(fn + 2),
          static_cast<guest_ea>(fn + 3), static_cast<guest_ea>(fn + 4)}) {
        CHECK(find_frontend_observation(
                  result, FrontendBarrier::B1,
                  FrontendCandidateKind::InstructionCandidate,
                  ea) == nullptr);
    }

    BarrierLedger ledger;
    std::vector<PassDiagnostic> diagnostics;
    FrontendInventoryObserverInput observer_input;
    observer_input.function_ea = fn;
    observer_input.inventory_ok = true;
    observer_input.observations = result.observations;
    CHECK(observe_frontend_inventory(observer_input, &ledger, &diagnostics));
    std::size_t transformed = 0;
    std::size_t drops = 0;
    std::size_t unaccounted = 0;
    std::size_t known_gaps = 0;
    for (const CoverageLedgerEntry& entry : ledger.entries(
             BarrierId::B0_InstructionToFunction)) {
        if (entry.disposition == CoverageDisposition::Transformed) {
            ++transformed;
        } else if (entry.disposition ==
                   CoverageDisposition::ExplicitDrop) {
            ++drops;
            CHECK(entry.drop_decision.has_value());
            if (entry.drop_decision.has_value()) {
                const DropDecision& drop = *entry.drop_decision;
                if (drop.reason == DropReason::Padding) {
                    CHECK(drop.owner == Owner::Module01);
                    CHECK(drop.evidence.kind == EvidenceKind::Padding);
                    CHECK(drop.effect_proof.kind ==
                          EffectProofKind::NoObservableEffect);
                    CHECK(drop.pass == kPassF0FrontendCandidates);
                    CHECK(drop.policy == PolicyId::M1aDefault);
                    CHECK(drop.item.source_ea == fn + 1);
                } else if (drop.reason == DropReason::ExcludedWindow) {
                    CHECK(drop.owner == Owner::Module03);
                    CHECK(drop.evidence.kind ==
                          EvidenceKind::WindowExclusion);
                    CHECK(drop.item.source_ea == fn + 3);
                } else {
                    CHECK(false);
                }
            }
        } else if (entry.disposition == CoverageDisposition::Unaccounted) {
            ++unaccounted;
            CHECK(entry.reason == UnaccountedReason::FrontendWindowFailed);
            CHECK(entry.owner == Owner::Module03);
            CHECK(entry.disposer.empty());
            CHECK(entry.item.source_ea == fn + 4);
        } else if (entry.disposition == CoverageDisposition::KnownGap) {
            ++known_gaps;
        }
    }
    CHECK(transformed == 4);  // FunctionCandidate + 3 normal code candidates
    CHECK(drops == 2);
    CHECK(unaccounted == 1);
    CHECK(known_gaps == 0);
    // B1 candidate/obligation items are present; no CfgIrMember without F1.
    std::size_t b1_instruction_items = 0;
    std::size_t b1_obligations = 0;
    for (const CoverageLedgerEntry& entry :
         ledger.entries(BarrierId::B1_FunctionToMachine)) {
        if (entry.kind == ItemKind::InstructionCandidate) {
            ++b1_instruction_items;
            CHECK(entry.disposition == CoverageDisposition::Transformed);
            CHECK(entry.output_refs.size() == 1);
            if (!entry.output_refs.empty()) {
                CHECK(entry.output_refs.front().kind ==
                      CoverageOutputKind::MachineCandidate);
            }
        } else if (entry.kind == ItemKind::FunctionObligation) {
            ++b1_obligations;
            CHECK(entry.disposition == CoverageDisposition::Unaccounted);
            CHECK(entry.reason == UnaccountedReason::FrontendReject);
        } else {
            CHECK(entry.kind != ItemKind::CfgIrMember);
        }
    }
    CHECK(b1_instruction_items == 3);
    CHECK(b1_obligations == 1);

    // Registered handler gap: policy Other + named owner + proof on a
    // classify-failed candidate becomes a native KnownGapCandidate and only
    // the observer signs the KnownGap. B0 code candidates stay Transformed.
    {
        const guest_ea gap_fn = 0x62003000u;
        const std::vector<u8> gap_code = {0x0F, 0x0B, 0xC3};
        std::vector<abi::CodeRange> gap_ranges = {frontend_normal_range(
            gap_fn, static_cast<guest_ea>(gap_fn + gap_code.size()))};
        FunctionAnalysisOptions gap_options;
        gap_options.normal_ranges = gap_ranges;
        std::vector<FrontendPolicyEvidence> gap_evidence = {
            {FrontendPolicy::Other, FrontendOwner::Module06, gap_fn,
             static_cast<guest_ea>(gap_fn + 2), "EH funclet handler missing",
             "handler evidence registered by module 06"}};
        FrontendInventoryInput gap_input;
        gap_input.function_ea = gap_fn;
        gap_input.code =
            std::span<const u8>(gap_code.data(), gap_code.size());
        gap_input.windows = gap_options;
        gap_input.evidence = gap_evidence;
        FrontendInventoryResult gap_result;
        CHECK(run_frontend_inventory(gap_input, &gap_result));
        CHECK(gap_result.ok);
        const auto* gap_observation = find_frontend_observation(
            gap_result, FrontendBarrier::B1,
            FrontendCandidateKind::InstructionCandidate, gap_fn);
        CHECK(gap_observation != nullptr);
        if (gap_observation != nullptr) {
            CHECK(gap_observation->assessment ==
                  FrontendAssessment::KnownGapCandidate);
            CHECK(gap_observation->owner == FrontendOwner::Module06);
            CHECK(gap_observation->reason ==
                  FrontendReason::HandlerNotImplemented);
        }
        const auto* code_observation = find_frontend_observation(
            gap_result, FrontendBarrier::B0,
            FrontendCandidateKind::CodeCandidate, gap_fn);
        CHECK(code_observation != nullptr);
        if (code_observation != nullptr) {
            CHECK(code_observation->assessment ==
                  FrontendAssessment::TransformedCandidate);
        }
        // Non-fail-fast: the classify failure at gap_fn must not stop the
        // subsequent 0xC3 ret candidate from being enumerated.
        const auto* later_b1 = find_frontend_observation(
            gap_result, FrontendBarrier::B1,
            FrontendCandidateKind::InstructionCandidate,
            static_cast<guest_ea>(gap_fn + 2));
        CHECK(later_b1 != nullptr);
        if (later_b1 != nullptr) {
            CHECK(later_b1->assessment ==
                  FrontendAssessment::TransformedCandidate);
        }
        const auto* later_b0 = find_frontend_observation(
            gap_result, FrontendBarrier::B0,
            FrontendCandidateKind::CodeCandidate,
            static_cast<guest_ea>(gap_fn + 2));
        CHECK(later_b0 != nullptr);
        if (later_b0 != nullptr) {
            CHECK(later_b0->assessment ==
                  FrontendAssessment::TransformedCandidate);
        }
        BarrierLedger gap_ledger;
        FrontendInventoryObserverInput gap_observer;
        gap_observer.function_ea = gap_fn;
        gap_observer.inventory_ok = true;
        gap_observer.observations = gap_result.observations;
        gap_observer.evidence = gap_evidence;
        CHECK(observe_frontend_inventory(gap_observer, &gap_ledger,
                                         &diagnostics));
        bool candidate_gap = false;
        bool obligation_gap = false;
        for (const CoverageLedgerEntry& entry :
             gap_ledger.entries(BarrierId::B1_FunctionToMachine)) {
            if (entry.disposition != CoverageDisposition::KnownGap) {
                continue;
            }
            CHECK(entry.known_gap.has_value());
            if (entry.known_gap.has_value()) {
                CHECK(entry.known_gap->reason ==
                      GapReason::FrontendHandlerNotImplemented);
                CHECK(entry.known_gap->owner == Owner::Module06);
                CHECK(entry.known_gap->recorder ==
                      kPassF1MachineFrontend);
                CHECK(entry.known_gap->fallback == GapFallback::FailClosed);
                CHECK(entry.known_gap->product_behavior ==
                      ProductBehavior::FailClosed);
                CHECK(entry.known_gap->target_slice == "D6");
            }
            if (entry.kind == ItemKind::InstructionCandidate) {
                candidate_gap = true;
            }
            if (entry.kind == ItemKind::FunctionObligation) {
                obligation_gap = true;
            }
        }
        CHECK(candidate_gap);
        CHECK(obligation_gap);
        for (const CoverageLedgerEntry& entry :
             gap_ledger.entries(BarrierId::B0_InstructionToFunction)) {
            CHECK(entry.disposition != CoverageDisposition::KnownGap);
            CHECK(entry.disposition != CoverageDisposition::ExplicitDrop);
        }
    }

    // Decode failure at fn+1/fn+2 must not stop the scan: the 0xC3 ret at
    // fn+3 is still enumerated as B0/B1 candidates (non-fail-fast).
    {
        const guest_ea decode_fn = 0x62003500u;
        const std::vector<u8> decode_code = {0x55, 0x0F, 0x80, 0xC3};
        std::vector<abi::CodeRange> decode_ranges = {frontend_normal_range(
            decode_fn,
            static_cast<guest_ea>(decode_fn + decode_code.size()))};
        FunctionAnalysisOptions decode_options;
        decode_options.normal_ranges = decode_ranges;
        FrontendInventoryInput decode_input;
        decode_input.function_ea = decode_fn;
        decode_input.code =
            std::span<const u8>(decode_code.data(), decode_code.size());
        decode_input.windows = decode_options;
        FrontendInventoryResult decode_result;
        CHECK(run_frontend_inventory(decode_input, &decode_result));
        CHECK(decode_result.ok);
        bool has_decode_diagnostic = false;
        for (const FrontendDiagnostic& diagnostic :
             decode_result.diagnostics) {
            if (diagnostic.stage.has_value() &&
                *diagnostic.stage == FrontendStage::Decode) {
                has_decode_diagnostic = true;
            }
        }
        CHECK(has_decode_diagnostic);
        const auto* failed_b1 = find_frontend_observation(
            decode_result, FrontendBarrier::B1,
            FrontendCandidateKind::InstructionCandidate,
            static_cast<guest_ea>(decode_fn + 1));
        CHECK(failed_b1 != nullptr);
        if (failed_b1 != nullptr) {
            CHECK(failed_b1->assessment == FrontendAssessment::Unresolved);
            CHECK(failed_b1->reason == FrontendReason::FrontendReject);
        }
        const auto* later_b1 = find_frontend_observation(
            decode_result, FrontendBarrier::B1,
            FrontendCandidateKind::InstructionCandidate,
            static_cast<guest_ea>(decode_fn + 3));
        CHECK(later_b1 != nullptr);
        if (later_b1 != nullptr) {
            CHECK(later_b1->assessment ==
                  FrontendAssessment::TransformedCandidate);
        }
        const auto* later_b0 = find_frontend_observation(
            decode_result, FrontendBarrier::B0,
            FrontendCandidateKind::CodeCandidate,
            static_cast<guest_ea>(decode_fn + 3));
        CHECK(later_b0 != nullptr);
        if (later_b0 != nullptr) {
            CHECK(later_b0->assessment ==
                  FrontendAssessment::TransformedCandidate);
        }
    }

    // Padding/Data/Alignment/Unreachable policy evidence overrides decoded
    // candidates; only the observer signs ExplicitDrop after owner validation.
    {
        const guest_ea policy_fn = 0x62002500u;
        const std::vector<u8> policy_code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
        std::vector<abi::CodeRange> policy_ranges = {frontend_normal_range(
            policy_fn,
            static_cast<guest_ea>(policy_fn + policy_code.size()))};
        FunctionAnalysisOptions policy_options;
        policy_options.normal_ranges = policy_ranges;
        std::vector<FrontendPolicyEvidence> policy_evidence = {
            {FrontendPolicy::Data, FrontendOwner::Module01, policy_fn,
             static_cast<guest_ea>(policy_fn + 1), "data bytes",
             "no guest-visible effect"},
            {FrontendPolicy::Alignment, FrontendOwner::Module01,
             static_cast<guest_ea>(policy_fn + 1),
             static_cast<guest_ea>(policy_fn + 3), "alignment bytes",
             "no guest-visible effect"},
            {FrontendPolicy::Unreachable, FrontendOwner::Module03,
             static_cast<guest_ea>(policy_fn + 3),
             static_cast<guest_ea>(policy_fn + 4), "not reachable",
             "F0/F1 unreachable evidence"},
        };
        FrontendInventoryInput policy_input;
        policy_input.function_ea = policy_fn;
        policy_input.code = std::span<const u8>(policy_code.data(),
                                                policy_code.size());
        policy_input.windows = policy_options;
        policy_input.evidence = policy_evidence;
        FrontendInventoryResult policy_result;
        CHECK(run_frontend_inventory(policy_input, &policy_result));
        CHECK(policy_result.ok);
        const auto check_policy_observation =
            [&](guest_ea ea, FrontendPolicy policy) {
                const auto* observation = find_frontend_observation(
                    policy_result, FrontendBarrier::B1,
                    FrontendCandidateKind::InstructionCandidate, ea);
                CHECK(observation != nullptr);
                if (observation != nullptr) {
                    CHECK(observation->assessment ==
                          FrontendAssessment::PolicyDropCandidate);
                    CHECK(observation->policy == policy);
                }
            };
        check_policy_observation(policy_fn, FrontendPolicy::Data);
        check_policy_observation(static_cast<guest_ea>(policy_fn + 1),
                                 FrontendPolicy::Alignment);
        check_policy_observation(static_cast<guest_ea>(policy_fn + 3),
                                 FrontendPolicy::Unreachable);
        BarrierLedger policy_ledger;
        FrontendInventoryObserverInput policy_observer;
        policy_observer.function_ea = policy_fn;
        policy_observer.inventory_ok = true;
        policy_observer.observations = policy_result.observations;
        CHECK(observe_frontend_inventory(policy_observer, &policy_ledger,
                                         &diagnostics));
        const auto check_policy_drop =
            [&](guest_ea ea, DropReason reason, Owner owner,
                EvidenceKind evidence_kind) {
                const ItemId item =
                    ItemKey{BarrierId::B1_FunctionToMachine,
                            ItemKind::InstructionCandidate, policy_fn, ea, 0,
                            {}};
                const CoverageLedgerEntry* entry = find_ledger_entry(
                    policy_ledger, BarrierId::B1_FunctionToMachine, item);
                CHECK(entry != nullptr);
                if (entry != nullptr) {
                    CHECK(entry->disposition ==
                          CoverageDisposition::ExplicitDrop);
                    CHECK(entry->drop_decision.has_value());
                    if (entry->drop_decision.has_value()) {
                        CHECK(entry->drop_decision->reason == reason);
                        CHECK(entry->drop_decision->owner == owner);
                        CHECK(entry->drop_decision->evidence.kind ==
                              evidence_kind);
                    }
                }
            };
        check_policy_drop(policy_fn, DropReason::Data, Owner::Module01,
                          EvidenceKind::Data);
        check_policy_drop(static_cast<guest_ea>(policy_fn + 1),
                          DropReason::Alignment, Owner::Module01,
                          EvidenceKind::Alignment);
        check_policy_drop(static_cast<guest_ea>(policy_fn + 3),
                          DropReason::Unreachable, Owner::Module03,
                          EvidenceKind::Unreachable);
    }
}

void test_m3b2_inventory_batches_and_skip_only() {
    for (const BarrierId barrier :
         {BarrierId::B0_InstructionToFunction,
          BarrierId::B1_FunctionToMachine}) {
        const BarrierSpec* spec = find_barrier_spec(barrier);
        CHECK(spec != nullptr);
        if (spec != nullptr) {
            for (const DropReason reason :
                 {DropReason::Padding, DropReason::Data,
                  DropReason::Unreachable, DropReason::Alignment,
                  DropReason::ExcludedWindow,
                  DropReason::EhHandlerOrFunclet}) {
                CHECK(std::find(spec->allowed_drops.begin(),
                                spec->allowed_drops.end(),
                                reason) != spec->allowed_drops.end());
            }
        }
    }
    const guest_ea fn = 0x62004000u;
    const ItemId code_item =
        ItemKey{BarrierId::B0_InstructionToFunction, ItemKind::CodeCandidate,
                fn, static_cast<guest_ea>(fn + 1), 0, {}};
    const ItemId missing_item =
        ItemKey{BarrierId::B0_InstructionToFunction, ItemKind::CodeCandidate,
                fn, static_cast<guest_ea>(fn + 2), 0, {}};
    const auto transformed_code_item = [&](guest_ea source) {
        CoverageItem item;
        item.barrier = BarrierId::B0_InstructionToFunction;
        item.kind = ItemKind::CodeCandidate;
        item.item = ItemKey{BarrierId::B0_InstructionToFunction,
                            ItemKind::CodeCandidate, fn, source, 0, {}};
        item.sources = {SourceRef{source, 1}};
        item.disposition = CoverageDisposition::Transformed;
        item.disposer = kPassF0FrontendCandidates;
        item.owner = Owner::Module03;
        CoverageOutputRef ref;
        ref.kind = CoverageOutputKind::FunctionSlice;
        ref.item = ItemKey{BarrierId::B0_InstructionToFunction,
                           ItemKind::FunctionCandidate, fn, fn, 0, {}};
        ref.source = SourceRef{source, 1};
        item.output_refs.push_back(std::move(ref));
        return item;
    };
    const auto base_batch = [&]() {
        FrontendInventoryBatch batch;
        batch.barrier = BarrierId::B0_InstructionToFunction;
        batch.domain = InputDomainId::B0_CodeCandidates;
        batch.mode = BarrierDomainMode::Full;
        batch.owner = Owner::Module03;
        batch.recorder = kPassF0FrontendCandidates;
        batch.unresolved_reason = UnaccountedReason::FrontendReject;
        return batch;
    };
    {
        // Valid commit: evaluated item + missing declared item -> owner
        // computes Unaccounted (inventory never signs it).
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        FrontendInventoryBatch batch = base_batch();
        batch.declared_items = {code_item, missing_item};
        batch.evaluated_items = {transformed_code_item(fn + 1)};
        CHECK(ledger.commit_frontend_inventory_batch(batch, &diagnostics));
        const auto& entries =
            ledger.entries(BarrierId::B0_InstructionToFunction);
        CHECK(entries.size() == 2);
        const CoverageLedgerEntry* transformed =
            find_ledger_entry(ledger, BarrierId::B0_InstructionToFunction,
                              code_item);
        const CoverageLedgerEntry* missing =
            find_ledger_entry(ledger, BarrierId::B0_InstructionToFunction,
                              missing_item);
        CHECK(transformed != nullptr && missing != nullptr);
        if (transformed != nullptr) {
            CHECK(transformed->disposition ==
                  CoverageDisposition::Transformed);
            CHECK(transformed->output_refs.size() == 1);
        }
        if (missing != nullptr) {
            CHECK(missing->disposition ==
                  CoverageDisposition::Unaccounted);
            CHECK(missing->reason == UnaccountedReason::FrontendReject);
            CHECK(missing->owner == Owner::Module03);
            CHECK(missing->disposer.empty());
        }
        // Re-committing an existing item is rejected.
        CHECK(!ledger.commit_frontend_inventory_batch(batch, &diagnostics));
    }
    // Validation failures are atomic (no entry/domain mutation).
    {
        auto reject = [&](const FrontendInventoryBatch& batch) {
            BarrierLedger ledger;
            std::vector<PassDiagnostic> diagnostics;
            CHECK(!ledger.commit_frontend_inventory_batch(batch,
                                                          &diagnostics));
            CHECK(ledger.entries(BarrierId::B0_InstructionToFunction).empty());
            CHECK(ledger.domains().empty());
        };
        FrontendInventoryBatch duplicate = base_batch();
        duplicate.declared_items = {code_item, code_item};
        duplicate.evaluated_items = {transformed_code_item(fn + 1)};
        reject(duplicate);
        FrontendInventoryBatch outside = base_batch();
        outside.declared_items = {missing_item};
        outside.evaluated_items = {transformed_code_item(fn + 1)};
        reject(outside);
        FrontendInventoryBatch unaccounted = base_batch();
        unaccounted.declared_items = {code_item};
        CoverageItem bad_item = transformed_code_item(fn + 1);
        bad_item.disposition = CoverageDisposition::Unaccounted;
        unaccounted.evaluated_items = {bad_item};
        reject(unaccounted);
        FrontendInventoryBatch overlap = base_batch();
        overlap.declared_items = {code_item, missing_item};
        overlap.evaluated_items = {transformed_code_item(fn + 1)};
        overlap.unresolved_items = {code_item};
        reject(overlap);
        FrontendInventoryBatch unknown_owner = base_batch();
        unknown_owner.owner = Owner::Unknown;
        unknown_owner.declared_items = {code_item};
        unknown_owner.evaluated_items = {transformed_code_item(fn + 1)};
        reject(unknown_owner);
        FrontendInventoryBatch root_mode = base_batch();
        root_mode.mode = BarrierDomainMode::RootDiagnosticOnly;
        root_mode.declared_items = {code_item};
        root_mode.evaluated_items = {transformed_code_item(fn + 1)};
        reject(root_mode);
        FrontendInventoryBatch wrong_recorder = base_batch();
        wrong_recorder.recorder = "T.NotInPassGroup";
        wrong_recorder.declared_items = {code_item};
        wrong_recorder.evaluated_items = {transformed_code_item(fn + 1)};
        reject(wrong_recorder);
        {
            FrontendInventoryBatch disallowed = base_batch();
            disallowed.declared_items = {code_item};
            DropDecision nop_drop;
            nop_drop.barrier = BarrierId::B0_InstructionToFunction;
            nop_drop.item = code_item;
            nop_drop.pass = kPassF0FrontendCandidates;
            nop_drop.reason = DropReason::Nop;
            nop_drop.lifetime = DropLifetime::Permanent;
            nop_drop.owner = Owner::Module03;
            nop_drop.sources = {SourceRef{fn + 1, 1}};
            nop_drop.evidence = Evidence{EvidenceKind::Other, "nop"};
            nop_drop.effect_proof = EffectProof{
                EffectProofKind::NoObservableEffect, "no effect"};
            nop_drop.policy = PolicyId::M1aDefault;
            DropKey nop_key;
            nop_key.barrier = nop_drop.barrier;
            nop_key.item = nop_drop.item;
            nop_key.pass = nop_drop.pass;
            nop_key.reason = nop_drop.reason;
            nop_drop.id = make_drop_id(nop_key);
            CoverageItem dropped = transformed_code_item(fn + 1);
            dropped.disposition = CoverageDisposition::ExplicitDrop;
            dropped.output_refs.clear();
            dropped.drop = nop_drop;
            dropped.disposer = nop_drop.pass;
            disallowed.evaluated_items = {dropped};
            disallowed.drops = {nop_drop};
            reject(disallowed);
        }
        FrontendInventoryBatch extra_drop = base_batch();
        extra_drop.declared_items = {code_item};
        extra_drop.evaluated_items = {transformed_code_item(fn + 1)};
        DropDecision drop;
        drop.barrier = BarrierId::B0_InstructionToFunction;
        drop.item = code_item;
        drop.pass = kPassF0FrontendCandidates;
        drop.reason = DropReason::Padding;
        drop.lifetime = DropLifetime::Permanent;
        drop.owner = Owner::Module03;
        drop.sources = {SourceRef{fn + 1, 1}};
        drop.evidence = Evidence{EvidenceKind::Padding, "padding"};
        drop.effect_proof =
            EffectProof{EffectProofKind::NoObservableEffect, "no effect"};
        drop.policy = PolicyId::M1aDefault;
        DropKey drop_key;
        drop_key.barrier = drop.barrier;
        drop_key.item = drop.item;
        drop_key.pass = drop.pass;
        drop_key.reason = drop.reason;
        drop.id = make_drop_id(drop_key);
        extra_drop.drops = {drop};
        reject(extra_drop);
    }
    // Observer input integrity: mismatched report.function_ea is rejected;
    // a many-input collection failure happens before any batch commit.
    {
        FrontendInventoryObserverInput mismatch;
        mismatch.function_ea = 0x62008000u;
        mismatch.has_report = true;
        mismatch.report.function_ea = 0x62008004u;
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        CHECK(!observe_frontend_inventory(mismatch, &ledger, &diagnostics));
        CHECK(ledger.all_entries().empty());
        CHECK(ledger.domains().empty());

        FrontendInventoryObserverInput good;
        good.function_ea = 0x62008100u;
        good.inventory_ok = false;
        good.has_report = true;
        good.report.function_ea = good.function_ea;
        good.report.analyze_ok = false;
        good.report.failed_stage = FrontendStage::Decode;
        FrontendInventoryObserverInput bad = mismatch;
        const std::vector<FrontendInventoryObserverInput> inputs = {good,
                                                                     bad};
        CHECK(!observe_frontend_inventory_many(inputs, &ledger, &diagnostics));
        CHECK(ledger.all_entries().empty());
        CHECK(ledger.domains().empty());
    }
    // A KnownGapCandidate without a real proof is not signed as a KnownGap.
    {
        FrontendInventoryObserverInput observer_input;
        observer_input.function_ea = 0x62008200u;
        observer_input.inventory_ok = true;
        FrontendCandidateObservation observation;
        observation.barrier = FrontendBarrier::B1;
        observation.kind = FrontendCandidateKind::InstructionCandidate;
        observation.function_ea = observer_input.function_ea;
        observation.source_ea = observer_input.function_ea;
        observation.length = 1;
        observation.assessment = FrontendAssessment::KnownGapCandidate;
        observation.owner = FrontendOwner::Module06;
        observation.reason = FrontendReason::HandlerNotImplemented;
        observation.policy = FrontendPolicy::Other;
        observation.evidence_detail = "registered handler is missing";
        // proof intentionally empty.
        observer_input.observations = {observation};
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        CHECK(observe_frontend_inventory(observer_input, &ledger,
                                         &diagnostics));
        CHECK(ledger.known_gaps().empty());
        bool has_unaccounted_instruction = false;
        for (const CoverageLedgerEntry& entry :
             ledger.entries(BarrierId::B1_FunctionToMachine)) {
            if (entry.kind == ItemKind::InstructionCandidate &&
                entry.disposition == CoverageDisposition::Unaccounted) {
                has_unaccounted_instruction = true;
            }
        }
        CHECK(has_unaccounted_instruction);
    }
    // Skip-only: an inventory item cannot overlap an existing root gap in old
    // entries (no retire/replace/rewrite API).
    {
        const guest_ea root_a = 0x62004100u;
        const guest_ea root_b = 0x62004200u;
        const ItemId root_item =
            ItemKey{BarrierId::B0_InstructionToFunction,
                    ItemKind::FunctionCandidate, root_a, root_a, 0, {}};
        CoverageItem transformed_root;
        transformed_root.barrier = BarrierId::B0_InstructionToFunction;
        transformed_root.kind = ItemKind::FunctionCandidate;
        transformed_root.item = root_item;
        transformed_root.sources = {SourceRef{root_a, 0}};
        transformed_root.disposition = CoverageDisposition::Transformed;
        transformed_root.disposer = kPassF0FrontendCandidates;
        transformed_root.owner = Owner::Module03;
        CoverageOutputRef ref;
        ref.kind = CoverageOutputKind::FunctionSlice;
        ref.item = root_item;
        ref.source = SourceRef{root_a, 0};
        transformed_root.output_refs.push_back(std::move(ref));

        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        const RootCandidateBatch roots_batch =
            make_frontend_candidate_batch(
                std::vector<guest_ea>{root_a, root_b});
        CHECK(ledger.commit_root_candidate_batch(roots_batch, &diagnostics));
        FrontendInventoryBatch inventory = base_batch();
        inventory.domain = InputDomainId::B0_FunctionCandidates;
        inventory.declared_items = {root_item};
        inventory.evaluated_items = {transformed_root};
        CHECK(!ledger.commit_frontend_inventory_batch(inventory,
                                                       &diagnostics));
        CHECK(ledger.entries(BarrierId::B0_InstructionToFunction).size() ==
              2);
    }
    // Fresh ledger + root-batch skip: inventory root is represented only by
    // its candidate items; the non-inventoried root keeps its root KnownGap.
    {
        const guest_ea root_a = 0x62004100u;
        const guest_ea root_b = 0x62004200u;
        const ItemId root_item =
            ItemKey{BarrierId::B0_InstructionToFunction,
                    ItemKind::FunctionCandidate, root_a, root_a, 0, {}};
        CoverageItem transformed_root;
        transformed_root.barrier = BarrierId::B0_InstructionToFunction;
        transformed_root.kind = ItemKind::FunctionCandidate;
        transformed_root.item = root_item;
        transformed_root.sources = {SourceRef{root_a, 0}};
        transformed_root.disposition = CoverageDisposition::Transformed;
        transformed_root.disposer = kPassF0FrontendCandidates;
        transformed_root.owner = Owner::Module03;
        CoverageOutputRef ref;
        ref.kind = CoverageOutputKind::FunctionSlice;
        ref.item = root_item;
        ref.source = SourceRef{root_a, 0};
        transformed_root.output_refs.push_back(std::move(ref));

        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        FrontendInventoryBatch inventory = base_batch();
        inventory.domain = InputDomainId::B0_FunctionCandidates;
        inventory.declared_items = {root_item};
        inventory.evaluated_items = {transformed_root};
        CHECK(ledger.commit_frontend_inventory_batch(inventory,
                                                      &diagnostics));
        const RootCandidateBatch roots_batch =
            make_frontend_candidate_batch(std::vector<guest_ea>{root_b});
        CHECK(ledger.commit_root_candidate_batch(roots_batch, &diagnostics));
        const auto& entries =
            ledger.entries(BarrierId::B0_InstructionToFunction);
        CHECK(entries.size() == 2);
        std::size_t root_a_known_gaps = 0;
        for (const CoverageLedgerEntry& entry : entries) {
            if (entry.item.function_ea == root_a &&
                entry.disposition == CoverageDisposition::KnownGap) {
                ++root_a_known_gaps;
            }
        }
        CHECK(root_a_known_gaps == 0);
        bool found_mode_join = false;
        for (const InputDomain& domain : ledger.domains()) {
            if (domain.barrier == BarrierId::B0_InstructionToFunction &&
                domain.id == InputDomainId::B0_FunctionCandidates) {
                found_mode_join = true;
                CHECK(domain.mode == BarrierDomainMode::RootDiagnosticOnly);
                CHECK(domain.items.size() == 2);
            }
        }
        CHECK(found_mode_join);
    }
    // A full-only inventory domain (no root batch in a fresh ledger) is Full.
    {
        const guest_ea root_a = 0x62004300u;
        const ItemId root_item =
            ItemKey{BarrierId::B0_InstructionToFunction,
                    ItemKind::FunctionCandidate, root_a, root_a, 0, {}};
        CoverageItem transformed_root;
        transformed_root.barrier = BarrierId::B0_InstructionToFunction;
        transformed_root.kind = ItemKind::FunctionCandidate;
        transformed_root.item = root_item;
        transformed_root.sources = {SourceRef{root_a, 0}};
        transformed_root.disposition = CoverageDisposition::Transformed;
        transformed_root.disposer = kPassF0FrontendCandidates;
        transformed_root.owner = Owner::Module03;
        CoverageOutputRef ref;
        ref.kind = CoverageOutputKind::FunctionSlice;
        ref.item = root_item;
        ref.source = SourceRef{root_a, 0};
        transformed_root.output_refs.push_back(std::move(ref));
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        FrontendInventoryBatch inventory = base_batch();
        inventory.domain = InputDomainId::B0_FunctionCandidates;
        inventory.declared_items = {root_item};
        inventory.evaluated_items = {transformed_root};
        CHECK(ledger.commit_frontend_inventory_batch(inventory,
                                                      &diagnostics));
        bool found_full = false;
        for (const InputDomain& domain : ledger.domains()) {
            if (domain.barrier == BarrierId::B0_InstructionToFunction &&
                domain.id == InputDomainId::B0_FunctionCandidates) {
                found_full = true;
                CHECK(domain.mode == BarrierDomainMode::Full);
            }
        }
        CHECK(found_full);
    }
}

void test_m3b2_observer_f1_bridge() {
    const guest_ea fn = 0x62005000u;
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
    std::vector<abi::CodeRange> ranges = {
        frontend_normal_range(fn, static_cast<guest_ea>(fn + code.size()))};
    FunctionAnalysisOptions options;
    options.normal_ranges = ranges;
    FrontendInventoryInput input;
    input.function_ea = fn;
    input.code = std::span<const u8>(code.data(), code.size());
    input.windows = options;
    FrontendInventoryResult inventory;
    CHECK(run_frontend_inventory(input, &inventory));
    CHECK(inventory.ok);

    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    FrontendReport report;
    CHECK(analyze_function(std::span<const u8>(code.data(), code.size()), fn,
                           options, &analysis, &diagnostic, &report));
    CHECK(report.analyze_ok);
    CHECK(report.cfg_completed);
    CHECK(report.has_reachable_evidence);
    CHECK(!report.reachable_insn_eas.empty());

    // Native observations only carry candidate assessment kinds; CfgIr/
    // MachineIr members are produced by the observer from the F1 report.
    for (const FrontendCandidateObservation& observation :
         inventory.observations) {
        CHECK(observation.assessment ==
                  FrontendAssessment::TransformedCandidate ||
              observation.assessment ==
                  FrontendAssessment::PolicyDropCandidate ||
              observation.assessment ==
                  FrontendAssessment::KnownGapCandidate ||
              observation.assessment == FrontendAssessment::Unresolved);
    }

    {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        FrontendInventoryObserverInput observer_input;
        observer_input.function_ea = fn;
        observer_input.inventory_ok = true;
        observer_input.observations = inventory.observations;
        observer_input.has_report = true;
        observer_input.report = report;
        CHECK(observe_frontend_inventory(observer_input, &ledger,
                                         &diagnostics));
        bool obligation_transformed = false;
        std::size_t cfg_ir_members = 0;
        for (const CoverageLedgerEntry& entry :
             ledger.entries(BarrierId::B1_FunctionToMachine)) {
            CHECK(entry.disposition != CoverageDisposition::Unaccounted);
            if (entry.kind == ItemKind::FunctionObligation) {
                CHECK(entry.disposition ==
                      CoverageDisposition::Transformed);
                CHECK(entry.output_refs.size() == 1);
                if (!entry.output_refs.empty()) {
                    CHECK(entry.output_refs.front().kind ==
                          CoverageOutputKind::FunctionObligation);
                }
                obligation_transformed = true;
            } else if (entry.kind == ItemKind::CfgIrMember) {
                ++cfg_ir_members;
                CHECK(entry.disposition ==
                      CoverageDisposition::Transformed);
                CHECK(entry.output_refs.size() == 1);
                if (!entry.output_refs.empty()) {
                    CHECK(entry.output_refs.front().kind ==
                          CoverageOutputKind::MachineIrMember);
                }
            } else if (entry.kind ==
                       ItemKind::InstructionCandidate) {
                CHECK(entry.disposition ==
                      CoverageDisposition::Transformed);
                CHECK(entry.output_refs.size() == 1);
                if (!entry.output_refs.empty()) {
                    CHECK(entry.output_refs.front().kind ==
                          CoverageOutputKind::MachineCandidate);
                }
            }
        }
        CHECK(obligation_transformed);
        CHECK(cfg_ir_members == report.reachable_insn_eas.size());
    }
    // Observer-only unreachable drop: a candidate outside the F1 reachable set
    // is ExplicitDrop(Unreachable); it never becomes a CfgIrMember.
    {
        std::vector<FrontendCandidateObservation> observations =
            inventory.observations;
        FrontendCandidateObservation extra;
        extra.barrier = FrontendBarrier::B1;
        extra.kind = FrontendCandidateKind::InstructionCandidate;
        extra.function_ea = fn;
        extra.source_ea = static_cast<guest_ea>(fn + 0x10);
        extra.length = 1;
        extra.assessment = FrontendAssessment::TransformedCandidate;
        extra.policy = FrontendPolicy::Other;
        extra.owner = FrontendOwner::Module03;
        extra.reason = FrontendReason::Other;
        observations.push_back(extra);
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        FrontendInventoryObserverInput observer_input;
        observer_input.function_ea = fn;
        observer_input.inventory_ok = true;
        observer_input.observations = observations;
        observer_input.has_report = true;
        observer_input.report = report;
        CHECK(observe_frontend_inventory(observer_input, &ledger,
                                         &diagnostics));
        const ItemId extra_item =
            ItemKey{BarrierId::B1_FunctionToMachine,
                    ItemKind::InstructionCandidate, fn,
                    static_cast<guest_ea>(fn + 0x10), 0, {}};
        const CoverageLedgerEntry* unreachable =
            find_ledger_entry(ledger, BarrierId::B1_FunctionToMachine,
                              extra_item);
        CHECK(unreachable != nullptr);
        if (unreachable != nullptr) {
            CHECK(unreachable->disposition ==
                  CoverageDisposition::ExplicitDrop);
            CHECK(unreachable->drop.has_value());
            if (unreachable->drop.has_value()) {
                CHECK(unreachable->drop_decision.has_value());
                if (unreachable->drop_decision.has_value()) {
                    CHECK(unreachable->drop_decision->reason ==
                          DropReason::Unreachable);
                    CHECK(unreachable->drop_decision->owner ==
                          Owner::Module03);
                    CHECK(unreachable->drop_decision->evidence.kind ==
                          EvidenceKind::Unreachable);
                    CHECK(unreachable->drop_decision->effect_proof.kind ==
                          EffectProofKind::Unreachable);
                }
            }
        }
        std::size_t cfg_ir_members = 0;
        for (const CoverageLedgerEntry& entry :
             ledger.entries(BarrierId::B1_FunctionToMachine)) {
            if (entry.kind == ItemKind::CfgIrMember) {
                ++cfg_ir_members;
                CHECK(entry.item.source_ea !=
                      static_cast<guest_ea>(fn + 0x10));
            }
        }
        CHECK(cfg_ir_members == report.reachable_insn_eas.size());
    }
    // Failed F1 stage bridge: all failure stages map to Unaccounted with the
    // owner/reason contract and never produce CfgIrMember.
    auto check_failure = [&](std::optional<FrontendStage> stage,
                             bool analyze_ok, bool cfg_completed,
                             bool reachable_evidence,
                             UnaccountedReason expected_reason,
                             Owner expected_owner) {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        FrontendInventoryObserverInput observer_input;
        observer_input.function_ea = fn;
        observer_input.inventory_ok = false;
        observer_input.has_report = true;
        observer_input.report.function_ea = fn;
        observer_input.report.analyze_ok = analyze_ok;
        observer_input.report.cfg_completed = cfg_completed;
        observer_input.report.failed_stage = stage;
        observer_input.report.failure_code = "gen.test";
        observer_input.report.has_reachable_evidence = reachable_evidence;
        if (reachable_evidence) {
            observer_input.report.reachable_insn_eas = {fn};
        }
        CHECK(observe_frontend_inventory(observer_input, &ledger,
                                         &diagnostics));
        const auto& entries = ledger.entries(BarrierId::B1_FunctionToMachine);
        CHECK(entries.size() == 1);
        if (entries.size() == 1) {
            CHECK(entries.front().kind == ItemKind::FunctionObligation);
            CHECK(entries.front().disposition ==
                  CoverageDisposition::Unaccounted);
            CHECK(entries.front().reason == expected_reason);
            CHECK(entries.front().owner == expected_owner);
            CHECK(entries.front().disposer.empty());
        }
        for (const CoverageLedgerEntry& entry : entries) {
            CHECK(entry.kind != ItemKind::CfgIrMember);
        }
        for (const InputDomain& domain : ledger.domains()) {
            CHECK(domain.id != InputDomainId::B1_CfgIrMembers);
        }
    };
    check_failure(FrontendStage::Windows, false, false, false,
                  UnaccountedReason::FrontendWindowFailed, Owner::Module01);
    check_failure(FrontendStage::Decode, false, false, false,
                  UnaccountedReason::FrontendReject, Owner::Module03);
    check_failure(FrontendStage::Classify, false, false, false,
                  UnaccountedReason::FrontendReject, Owner::Module03);
    check_failure(FrontendStage::Cfg, false, false, false,
                  UnaccountedReason::FrontendCfgFailed, Owner::Module03);
    check_failure(FrontendStage::Structure, false, true, false,
                  UnaccountedReason::FrontendStructureFailed,
                  Owner::Module03);
    check_failure(FrontendStage::Dataflow, false, true, false,
                  UnaccountedReason::FrontendDataflowFailed,
                  Owner::Module03);
    check_failure(std::nullopt, true, false, false,
                  UnaccountedReason::FrontendCfgFailed, Owner::Module03);
    check_failure(std::nullopt, true, true, false,
                  UnaccountedReason::FrontendCfgFailed, Owner::Module03);

    // Inventory never runs the CFG: a jump outside the window fails F1 at the
    // Cfg stage, while the inventory still scans all candidates and the
    // observer records the CFG failure obligation without CfgIrMember.
    {
        const guest_ea cfg_fn = 0x62006000u;
        const std::vector<u8> cfg_code = {0x55, 0x8B, 0xEC, 0xE9, 0x7F,
                                          0x00, 0x00, 0x00};
        std::vector<abi::CodeRange> cfg_ranges = {frontend_normal_range(
            cfg_fn, static_cast<guest_ea>(cfg_fn + cfg_code.size()))};
        FunctionAnalysisOptions cfg_options;
        cfg_options.normal_ranges = cfg_ranges;
        FunctionAnalysis cfg_analysis;
        Diagnostic cfg_diagnostic;
        FrontendReport cfg_report;
        CHECK(!analyze_function(
            std::span<const u8>(cfg_code.data(), cfg_code.size()), cfg_fn,
            cfg_options, &cfg_analysis, &cfg_diagnostic, &cfg_report));
        CHECK(cfg_report.failed_stage.has_value());
        if (cfg_report.failed_stage.has_value()) {
            CHECK(*cfg_report.failed_stage == FrontendStage::Cfg);
        }
        FrontendInventoryInput cfg_input;
        cfg_input.function_ea = cfg_fn;
        cfg_input.code =
            std::span<const u8>(cfg_code.data(), cfg_code.size());
        cfg_input.windows = cfg_options;
        FrontendInventoryResult cfg_inventory;
        CHECK(run_frontend_inventory(cfg_input, &cfg_inventory));
        CHECK(cfg_inventory.ok);
        std::size_t instruction_candidates = 0;
        for (const FrontendCandidateObservation& observation :
             cfg_inventory.observations) {
            if (observation.barrier == FrontendBarrier::B1 &&
                observation.kind ==
                    FrontendCandidateKind::InstructionCandidate) {
                ++instruction_candidates;
                CHECK(observation.assessment ==
                      FrontendAssessment::TransformedCandidate);
            }
        }
        CHECK(instruction_candidates >= 3);
        BarrierLedger cfg_ledger;
        std::vector<PassDiagnostic> cfg_diagnostics;
        FrontendInventoryObserverInput cfg_observer;
        cfg_observer.function_ea = cfg_fn;
        cfg_observer.inventory_ok = true;
        cfg_observer.observations = cfg_inventory.observations;
        cfg_observer.has_report = true;
        cfg_observer.report = cfg_report;
        CHECK(observe_frontend_inventory(cfg_observer, &cfg_ledger,
                                         &cfg_diagnostics));
        bool found_cfg_obligation = false;
        for (const CoverageLedgerEntry& entry :
             cfg_ledger.entries(BarrierId::B1_FunctionToMachine)) {
            CHECK(entry.kind != ItemKind::CfgIrMember);
            if (entry.kind == ItemKind::FunctionObligation) {
                found_cfg_obligation = true;
                CHECK(entry.disposition ==
                      CoverageDisposition::Unaccounted);
                CHECK(entry.reason ==
                      UnaccountedReason::FrontendCfgFailed);
                CHECK(entry.owner == Owner::Module03);
            }
        }
        CHECK(found_cfg_obligation);
    }
}

void test_m3b2_sidecar_integration() {
    const guest_ea fn = 0x62007000u;
    const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
    std::vector<abi::CodeRange> ranges = {
        frontend_normal_range(fn, static_cast<guest_ea>(fn + code.size()))};
    FunctionAnalysisOptions options;
    options.normal_ranges = ranges;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    FrontendReport report;
    CHECK(analyze_function(std::span<const u8>(code.data(), code.size()), fn,
                           options, &analysis, &diagnostic, &report));
    CHECK(report.analyze_ok && report.cfg_completed &&
          report.has_reachable_evidence);
    FrontendInventoryInput input;
    input.function_ea = fn;
    input.code = std::span<const u8>(code.data(), code.size());
    input.windows = options;
    FrontendInventoryResult inventory;
    CHECK(run_frontend_inventory(input, &inventory));
    CHECK(inventory.ok);
    std::vector<FrontendCandidateObservation> observations =
        inventory.observations;
    FrontendCandidateObservation extra;
    extra.barrier = FrontendBarrier::B1;
    extra.kind = FrontendCandidateKind::InstructionCandidate;
    extra.function_ea = fn;
    extra.source_ea = static_cast<guest_ea>(fn + 0x10);
    extra.length = 1;
    extra.assessment = FrontendAssessment::TransformedCandidate;
    extra.policy = FrontendPolicy::Other;
    extra.owner = FrontendOwner::Module03;
    extra.reason = FrontendReason::Other;
    observations.push_back(extra);
    BarrierLedger ledger;
    std::vector<PassDiagnostic> diagnostics;
    FrontendInventoryObserverInput observer_input;
    observer_input.function_ea = fn;
    observer_input.inventory_ok = true;
    observer_input.observations = observations;
    observer_input.has_report = true;
    observer_input.report = report;
    CHECK(observe_frontend_inventory(observer_input, &ledger, &diagnostics));

    BarrierSidecarInput sidecar;
    sidecar.inputs.asset_sha256 = "sha";
    sidecar.inputs.asset_size_bytes = 1;
    sidecar.inputs.module_id = 1;
    sidecar.inputs.module_id_role = "test-fixture";
    sidecar.inputs.extent_other_entries = "none";
    sidecar.inputs.non_normal_windows = "none";
    sidecar.inputs.ecx_role = "facts-auto";
    sidecar.inputs.frame_plan = "none";
    sidecar.inputs.eh_emit_plan = "none";
    sidecar.inputs.function_table = "local";
    sidecar.inputs.closure_unique_roots = 1;
    sidecar.inputs.closure_sha256 = "closure";
    sidecar.root_ledger = snapshot_ledger(ledger);
    sidecar.roots = {{fn, "pe-entry", "generated"}};
    std::string json;
    std::string json_again;
    std::string error;
    CHECK(serialize_barrier_sidecar(sidecar, &json, &error));
    CHECK(serialize_barrier_sidecar(sidecar, &json_again, &error));
    CHECK(json == json_again);
    const std::string b0 = global_barrier_substring(json, "B0");
    const std::string b1 = global_barrier_substring(json, "B1");
    CHECK(contains(b0, "\"status\": \"computed\""));
    CHECK(contains(b0, "\"domain_mode\": \"full\""));
    CHECK(contains(b1, "\"status\": \"computed\""));
    CHECK(contains(b1, "\"domain_mode\": \"full\""));
    CHECK(contains(json, "\"kind\": \"FunctionCandidate\""));
    CHECK(contains(json, "\"kind\": \"CodeCandidate\""));
    CHECK(contains(json, "\"kind\": \"InstructionCandidate\""));
    CHECK(contains(json, "\"kind\": \"FunctionObligation\""));
    CHECK(contains(json, "\"kind\": \"CfgIrMember\""));
    CHECK(contains(json, "\"kind\": \"MachineCandidate\""));
    CHECK(contains(json, "\"kind\": \"MachineIrMember\""));
    CHECK(contains(json, "\"kind\": \"FunctionSlice\""));
    CHECK(contains(json, "\"reason_code\": \"Unreachable\""));
    CHECK(contains(json, "\"legacy_headline\": \"generated\""));
    CHECK(!contains(json, "\"kind\": \"FunctionRoot\""));
    CHECK(!contains(json, "\"owner\": \"Unknown\""));
    CHECK(contains(json, "\"id\": \"B1.InstructionCandidates\""));
    CHECK(contains(json, "\"id\": \"B1.CfgIr\""));
    std::size_t cfg_ir_covered = 0;
    CHECK(extract_int_field(b1, "\"cfg_ir_covered\"", &cfg_ir_covered));
    // CfgIrMember (one per F1 reachable EA) + the transformed FunctionObligation;
    // the unreachable candidate drop is InstructionCandidate and is excluded.
    CHECK(cfg_ir_covered == report.reachable_insn_eas.size() + 1);
    // H-1: every obligation counts only records belonging to its own declared
    // domain(s). No "unmatched record falls into the main domain" fallback.
    std::size_t b0_function_entries = 0;
    std::size_t b0_code_entries = 0;
    std::size_t b1_instruction_entries = 0;
    std::size_t b1_cfg_ir_entries = 0;
    for (const CoverageLedgerEntry& entry :
         ledger.entries(BarrierId::B0_InstructionToFunction)) {
        if (entry.kind == ItemKind::FunctionCandidate) {
            ++b0_function_entries;
        } else if (entry.kind == ItemKind::CodeCandidate) {
            ++b0_code_entries;
        }
    }
    for (const CoverageLedgerEntry& entry :
         ledger.entries(BarrierId::B1_FunctionToMachine)) {
        if (entry.kind == ItemKind::InstructionCandidate) {
            ++b1_instruction_entries;
        } else if (entry.kind == ItemKind::FunctionObligation ||
                   entry.kind == ItemKind::CfgIrMember) {
            ++b1_cfg_ir_entries;
        }
    }
    const auto check_obligation = [&](const std::string& barrier_json,
                                      const std::string& id,
                                      std::size_t expected) {
        const std::string object = obligation_object(barrier_json, id);
        CHECK(!object.empty());
        std::size_t input_items = 0;
        std::size_t committed_items = 0;
        CHECK(extract_int_field(object, "\"input_items\"", &input_items));
        CHECK(extract_int_field(object, "\"committed_items\"",
                                &committed_items));
        CHECK(committed_items <= input_items);
        CHECK(committed_items == expected);
        CHECK(input_items == expected);
    };
    check_obligation(b0, "B0.FunctionCandidates", b0_function_entries);
    check_obligation(b0, "B0.CodeCandidates", b0_code_entries);
    check_obligation(b1, "B1.FrontendAnalyzeFailedRoots", 0);
    check_obligation(b1, "B1.InstructionCandidates", b1_instruction_entries);
    check_obligation(b1, "B1.CfgIr", b1_cfg_ir_entries);
    CHECK(b1_instruction_entries > 0);
    CHECK(b1_cfg_ir_entries > 0);
}

void test_m3b2_inventory_static_guards() {
    std::string validator_header;
    std::string validator_source;
    std::string ledger_header;
    std::string ledger_source;
    std::string observer_source;
    std::string sidecar_source;
    std::string product_source;
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/validator.h",
                         &validator_header));
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/validator.cpp",
                         &validator_source));
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/barrier_ledger.h",
                         &ledger_header));
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/barrier_ledger.cpp",
                         &ledger_source));
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/m1a_observer.cpp",
                         &observer_source));
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/barrier_sidecar.cpp",
                         &sidecar_source));
    CHECK(read_text_file(std::string(AGE_ENGINE_SOURCE_DIR) +
                             "/src/codegen/function_codegen.cpp",
                         &product_source));
    if (validator_header.empty() || validator_source.empty() ||
        ledger_header.empty() || ledger_source.empty() ||
        observer_source.empty() || sidecar_source.empty() ||
        product_source.empty()) {
        return;
    }
    // Inventory native section: no CFG/structure/dataflow/ABI/call-plan/
    // codegen calls and no coverage/pass/action types; it reuses the unique
    // decoder, classifier and window helper.
    const std::string begin_marker =
        "M3b-2 frontend inventory implementation begin";
    const std::string end_marker =
        "M3b-2 frontend inventory implementation end";
    const std::size_t begin_pos = validator_source.find(begin_marker);
    const std::size_t end_pos = validator_source.find(end_marker);
    CHECK(begin_pos != std::string::npos);
    CHECK(end_pos != std::string::npos && end_pos > begin_pos);
    if (begin_pos != std::string::npos && end_pos != std::string::npos &&
        end_pos > begin_pos) {
        const std::string segment =
            validator_source.substr(begin_pos, end_pos - begin_pos);
        for (const char* token :
             {"build_cfg", "analyze_function",
              "recognize_function_structure", "analyze_cfg_flags",
              "resolve_call_plans", "generate_function", "ActionProgram",
              "FunctionAnalysis", "PassDiagnostic", "CoverageItem",
              "BarrierId", "ItemKind", "DropDecision", "KnownGap",
              "BarrierLedger", "Owner", "CfgIrMember", "MachineIrMember",
              "FunctionObligation", "TransformedCfgIrMember",
              "infer_generic_abi_from_facts", "abi_facts_from_analysis",
              "write_function", "out_builder", "PassManager",
              "AnalysisStore", "dataflow"}) {
            CHECK(!contains_identifier(segment, token));
        }
        CHECK(contains(segment, "decode_instruction("));
        CHECK(contains(segment, "classify_union_callback("));
        CHECK(contains(segment, "normalize_frontend_windows("));
        CHECK(contains(segment, "run_frontend_inventory("));
        CHECK(!contains_identifier(segment, "f1_report"));
    }
    CHECK(!contains_identifier(validator_source,
                               "TransformedCfgIrMember"));
    CHECK(!contains_identifier(validator_header,
                               "TransformedCfgIrMember"));
    // FrontendInventoryInput must not carry an F1 report member.
    const std::size_t input_pos =
        validator_header.find("struct FrontendInventoryInput");
    CHECK(input_pos != std::string::npos);
    if (input_pos != std::string::npos) {
        const std::size_t input_end =
            validator_header.find("};", input_pos);
        CHECK(input_end != std::string::npos);
        if (input_end != std::string::npos) {
            const std::string input_block =
                validator_header.substr(input_pos, input_end - input_pos);
            CHECK(!contains(input_block, "FrontendReport"));
            CHECK(!contains(input_block, "f1_report"));
        }
    }
    // Single inventory implementation: only validator.cpp defines it; the
    // product/generation entry never calls inventory/observer.
    std::size_t run_definitions = 0;
    for (std::size_t p = validator_source.find("bool run_frontend_inventory(");
         p != std::string::npos;
         p = validator_source.find("bool run_frontend_inventory(",
                                   p + 1)) {
        ++run_definitions;
    }
    CHECK(run_definitions == 1);
    for (const std::string* source :
         {&ledger_source, &observer_source, &sidecar_source, &product_source}) {
        CHECK(!contains(*source, "bool run_frontend_inventory("));
    }
    CHECK(!contains(product_source, "run_frontend_inventory"));
    CHECK(!contains(product_source, "observe_frontend_inventory"));
    CHECK(!contains(product_source, "FrontendInventoryBatch"));
    // Single ledger owner batch; no retire/replace/superseded API.
    CHECK(contains(ledger_header, "struct FrontendInventoryBatch"));
    CHECK(contains(ledger_header, "commit_frontend_inventory_batch"));
    std::size_t commit_definitions = 0;
    for (std::size_t p = ledger_source.find(
             "bool BarrierLedger::commit_frontend_inventory_batch(");
         p != std::string::npos;
         p = ledger_source.find(
             "bool BarrierLedger::commit_frontend_inventory_batch(", p + 1)) {
        ++commit_definitions;
    }
    CHECK(commit_definitions == 1);
    CHECK(contains(ledger_source, "ledger.inventory_unaccounted"));
    CHECK(contains(ledger_source, "ledger.inventory_unresolved_reason"));
    for (const char* token :
         {"retire_inventory", "retire_root", "retire_frontend",
          "retire_domain", "superseded", "Retired"}) {
        CHECK(!contains_identifier(ledger_header, token));
        CHECK(!contains_identifier(ledger_source, token));
    }
    // The observer is the only place consuming the F1 report for CfgIr/MachineIr
    // members and the three-condition trust gate.
    CHECK(contains(observer_source, "input.report.analyze_ok"));
    CHECK(contains(observer_source, "input.report.cfg_completed"));
    CHECK(contains(observer_source, "input.report.has_reachable_evidence"));
    CHECK(contains(observer_source, "ItemKind::CfgIrMember"));
    CHECK(contains(observer_source, "CoverageOutputKind::MachineIrMember"));
    CHECK(!contains_identifier(observer_source,
                               "TransformedCfgIrMember"));
    CHECK(contains(sidecar_source, "domain_mode_for("));
    CHECK(contains(sidecar_source, "root_flags"));
    CHECK(contains(sidecar_source, "PerRootBarrierFlags"));
}

int main() {
    test_barrier_registry();
    test_root_batches();
    test_writer_trace_and_paths();
    test_b6_owner_batch();
    test_failed_pass_h5();
    test_gap_and_item_id_text();
    test_sidecar_schema_and_m2();
    test_sidecar_empty_domains_and_b2_failure();
    test_wrapper_and_p7_b5();
    test_m3a2a_fallback_policy_sidecar();
    test_m15_static_guard();
    test_old_json_static_compatibility();
    test_m3b2_inventory_native_scan();
    test_m3b2_inventory_evidence_and_observer();
    test_m3b2_inventory_batches_and_skip_only();
    test_m3b2_observer_f1_bridge();
    test_m3b2_sidecar_integration();
    test_m3b2_inventory_static_guards();
    if (g_failures != 0) {
        std::fprintf(stderr, "barrier_coverage_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("barrier_coverage_probe: %d checks passed\n", g_checks);
    return 0;
}
