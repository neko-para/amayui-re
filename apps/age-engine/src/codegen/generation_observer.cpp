// Module 03 M3a-1 test/coverage-only observed generation wrapper.
#include "codegen/generation_observer.h"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "codegen/barrier_ledger.h"
#include "codegen/out_trace.h"
#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {
namespace {

CoverageItem make_b6_transformed_item(
    guest_ea function_ea, const OutNodePath& path,
    const std::vector<OutputTextRange>& ranges) {
    CoverageItem item;
    item.barrier = BarrierId::B6_OutputToText;
    item.item = make_out_node_item(function_ea, path);
    item.kind = ItemKind::OutNode;
    item.disposition = CoverageDisposition::Transformed;
    item.disposer = kStageP8OutWriter;
    item.owner = Owner::Module03;
    for (const OutputTextRange& range : ranges) {
        CoverageOutputRef ref;
        ref.kind = CoverageOutputKind::TextRange;
        ref.out_node_path = path;
        ref.text_range = range;
        item.output_refs.push_back(std::move(ref));
    }
    return item;
}

void append_writer_failure_execution(
    guest_ea function_ea, const WriterTrace& trace, const std::string& code,
    GenerationObservation* observation) {
    std::vector<ItemId> declared =
        out_node_items_from_paths(function_ea, trace.declared_paths);
    InputDomain domain;
    domain.barrier = BarrierId::B6_OutputToText;
    domain.id = InputDomainId::B6_OutNodes;
    domain.mode = BarrierDomainMode::Full;
    domain.items = declared;
    PassExecution execution;
    execution.pass = kStageP8OutWriter;
    execution.function_ea = function_ea;
    execution.committed = false;
    execution.report.manifest.id = kStageP8OutWriter;
    execution.report.manifest.barrier = BarrierId::B6_OutputToText;
    execution.report.manifest.coverage.barrier =
        BarrierId::B6_OutputToText;
    execution.report.manifest.coverage.input_domains = {
        InputDomainId::B6_OutNodes};
    execution.report.manifest.owner = Owner::Module03;
    execution.report.ok = false;
    execution.declared_domain = std::move(domain);
    execution.uncommitted_items =
        make_output_writer_failed_items(function_ea, trace.declared_paths);
    execution.report.coverage_items = execution.uncommitted_items;
    PassDiagnostic diagnostic;
    diagnostic.code = "writer." + (code.empty() ? std::string("Failed")
                                                : code);
    diagnostic.form = "out_writer";
    diagnostic.reason = "the unique out writer failed; no partial TextRange";
    diagnostic.pass = kStageP8OutWriter;
    diagnostic.function_ea = function_ea;
    execution.report.diagnostics.push_back(diagnostic);
    execution.validation_diagnostics.push_back(diagnostic);
    observation->executions.push_back(std::move(execution));
    observation->diagnostics.push_back(diagnostic);
}

void commit_b6_success(guest_ea function_ea,
                       const WriterTrace& trace,
                       GenerationObservation* observation) {
    std::vector<ItemId> declared =
        out_node_items_from_paths(function_ea, trace.declared_paths);
    std::map<OutNodePath, std::vector<OutputTextRange>> ranges_by_path;
    for (const OutputTextRange& range : trace.ranges) {
        ranges_by_path[range.path].push_back(range);
    }
    std::vector<CoverageItem> transformed;
    transformed.reserve(declared.size());
    for (const OutNodePath& path : trace.declared_paths) {
        const auto it = ranges_by_path.find(path);
        std::vector<OutputTextRange> ranges;
        if (it != ranges_by_path.end()) {
            ranges = it->second;
        }
        transformed.push_back(
            make_b6_transformed_item(function_ea, path, ranges));
    }
    OutputToTextBatch batch;
    batch.function_ea = function_ea;
    batch.declared_items = std::move(declared);
    batch.transformed_items = std::move(transformed);
    batch.recorder = kStageP8OutWriter;
    batch.owner = Owner::Module03;
    std::vector<PassDiagnostic> diagnostics;
    if (!observation->ledger.commit_output_to_text_batch(batch,
                                                         &diagnostics)) {
        for (PassDiagnostic& diagnostic : diagnostics) {
            observation->diagnostics.push_back(std::move(diagnostic));
        }
    }
}

}  // namespace

bool observe_generate_function(const abi::FunctionEntry& entry,
                               const FunctionAnalysis& analysis,
                               const GenerateInputs& inputs,
                               ObservedGenerationResult* out) {
    if (out == nullptr) {
        return false;
    }
    *out = ObservedGenerationResult{};
    const bool generated = run_generation_core(
        entry, analysis, inputs, &out->result, &out->diagnostic,
        &out->observation);
    out->generated = generated;
    if (out->observation.writer_attempted) {
        if (out->observation.writer_ok) {
            commit_b6_success(entry.ea, out->observation.writer_trace,
                              &out->observation);
        } else {
            append_writer_failure_execution(
                entry.ea, out->observation.writer_trace,
                out->observation.writer_error_code, &out->observation);
        }
    }
    return generated;
}

}  // namespace age::engine::codegen
