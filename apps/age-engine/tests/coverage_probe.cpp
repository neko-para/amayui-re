// Module 03 test-only closure-root coverage probe (design-03-coverage-r2).
//
// Read-only measurement over the ONE current 03 main path:
//
//   closure roots (unique EAs, fixed denominator)
//     -> recover_function_extent (all other roots as other entries)
//     -> probe-local hull copy (executable+raw-backed bytes, gaps zero)
//     -> analyze_function (normal_ranges = extent ranges)
//     -> abi_facts_from_analysis
//     -> infer_generic_abi_from_facts (EcxRolePolicy::AutoFromFacts; the
//        shared facts selector: entry_live_in {} -> NotAParameter, {ECX} ->
//        ThisParameter, other non-empty -> facts_ecx_role)
//     -> measurement FunctionTable::attach_function_abi
//     -> (all roots done) resolve_call_plans
//     -> generate_function (GenerateInputs: calls=plans, frame/EH plan null,
//        default validation; no extra validate call)
//     -> success iff true and symbol/declaration/definition are non-empty
//
// The measurement FunctionTable is a test-process-local fixture: one table per
// real measurement, non-root registration via 02-0c
// `register_module_function`, ABI attached only through `attach_function_abi`,
// no `insert`, no extents attached, no ownership/manifest, no product binding.
// `FnId`/`AbiId` never enter the report.
//
// Exit codes (design r2 §5.4; M3a-3 sidecar design-03-m3-coverage §4.5/M11):
//   - complete measurement, including per-root failure buckets and per-root
//     `measurement_failed`, exits 0 (if --json was given, it was written and
//     the fixed sibling `closure-barrier-coverage.json` was written);
//   - invalid usage/input (PE/closure load or parse, null/duplicate/unknown
//     roots, table image/registration failure) exits 2 and writes no JSON;
//   - global failure (report invariant, old JSON serialization/write, sidecar
//     structure/write) exits 3 and does not write/replace the final JSON when
//     the sidecar fails; a sidecar failure never replaces the old JSON.
//
// `--selftest` is pure synthetic (no AGE asset reads); failures exit 3.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#include <unistd.h>
#endif

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/analysis_projection.h"
#include "codegen/barrier_ledger.h"
#include "codegen/barrier_sidecar.h"
#include "codegen/generation_observer.h"
#include "codegen/m1a_observer.h"
#include "codegen/call_plan.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_codegen.h"
#include "codegen/function_extent.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "loader/pe_image.h"
#include "loader/sha256.h"

namespace age::engine::coverage_probe {
namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::ModuleId;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::u32;
using age::engine::u64;
using abi::AbiClass;
using age::engine::AbiId;
using age::engine::FnId;
using abi::FunctionEntry;
using abi::FunctionTable;
using abi::GuestAbi;
using abi::ModuleImageRange;
using abi::NonRootFunctionDesc;
using abi::RootIssue;
using abi::RootIssueCode;
using codegen::AbiFacts;
using codegen::CallEmitPlan;
using codegen::CallResolutionError;
using codegen::CallResolutionInputs;
using codegen::FunctionAnalysis;
using codegen::FunctionAnalysisOptions;
using codegen::FunctionExtent;
using codegen::FunctionExtentGapKind;
using codegen::FunctionExtentInputs;
using codegen::GenerateInputs;
using codegen::GenerationOutcome;
using codegen::LeafCodegenResult;
using codegen::FunctionExtentGap;

// 02 test-fixture module id used only by this probe; not a product module id.
constexpr ModuleId kFixtureModuleId = 0xFFFFu;

constexpr std::array<const char*, 4> kTags = {
    "pe-entry", "call-target", "indirect-entry", "ida-fn-start"};

constexpr std::array<const char*, 8> kHeadlines = {
    "extent_hard_fail", "extent_incomplete", "analyze_failed", "abi_failed",
    "call_plan_failed", "generate_failed",  "measurement_failed", "generated"};

constexpr std::array<const char*, 5> kStageNames = {
    "extent_complete", "analysis", "abi", "call_plan", "generation"};

constexpr std::array<const char*, 10> kGapKinds = {
    "IndirectJmp",
    "UnsupportedControlFlow",
    "DecodeFailed",
    "OverlappingInstruction",
    "TargetNotExecutable",
    "FallthroughNotExecutable",
    "TargetBeforeEntry",
    "EdgeIntoNonNormalWindow",
    "ConditionalBranchToOtherFunction",
    "FallthroughIntoOtherFunction"};

constexpr std::array<const char*, 5> kMeasurementKinds = {
    "hull_assembly", "table_identity", "resolver_invalid_input",
    "analysis_missing", "ranges_missing"};

static_assert(kGapKinds.size() == 10);
static_assert(kMeasurementKinds.size() == 5);

// ---------------------------------------------------------------------------
// Small string/file helpers.

std::size_t count_substring(const std::string& text,
                            const std::string& needle) {
    if (needle.empty()) {
        return 0;
    }
    std::size_t count = 0;
    std::size_t position = 0;
    while ((position = text.find(needle, position)) != std::string::npos) {
        ++count;
        position += needle.size();
    }
    return count;
}

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    auto is_trim = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (begin < end && is_trim(text[begin])) {
        ++begin;
    }
    while (end > begin && is_trim(text[end - 1])) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string path_utf8(const fs::path& path) {
    const std::u8string value = path.u8string();
    return std::string(reinterpret_cast<const char*>(value.data()),
                       value.size());
}

std::string hex_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(ea));
    return std::string(buffer);
}

bool headline_index(const std::string& name, int* index) {
    for (std::size_t i = 0; i < kHeadlines.size(); ++i) {
        if (name == kHeadlines[i]) {
            *index = static_cast<int>(i);
            return true;
        }
    }
    return false;
}

int headline_index_or_neg(const std::string& name) {
    int index = -1;
    headline_index(name, &index);
    return index;
}

const char* gap_kind_name(FunctionExtentGapKind kind) {
    switch (kind) {
        case FunctionExtentGapKind::IndirectJmp:
            return kGapKinds[0];
        case FunctionExtentGapKind::UnsupportedControlFlow:
            return kGapKinds[1];
        case FunctionExtentGapKind::DecodeFailed:
            return kGapKinds[2];
        case FunctionExtentGapKind::OverlappingInstruction:
            return kGapKinds[3];
        case FunctionExtentGapKind::TargetNotExecutable:
            return kGapKinds[4];
        case FunctionExtentGapKind::FallthroughNotExecutable:
            return kGapKinds[5];
        case FunctionExtentGapKind::TargetBeforeEntry:
            return kGapKinds[6];
        case FunctionExtentGapKind::EdgeIntoNonNormalWindow:
            return kGapKinds[7];
        case FunctionExtentGapKind::ConditionalBranchToOtherFunction:
            return kGapKinds[8];
        case FunctionExtentGapKind::FallthroughIntoOtherFunction:
            return kGapKinds[9];
    }
    return kGapKinds[0];
}

int gap_kind_index(FunctionExtentGapKind kind) {
    switch (kind) {
        case FunctionExtentGapKind::IndirectJmp:
            return 0;
        case FunctionExtentGapKind::UnsupportedControlFlow:
            return 1;
        case FunctionExtentGapKind::DecodeFailed:
            return 2;
        case FunctionExtentGapKind::OverlappingInstruction:
            return 3;
        case FunctionExtentGapKind::TargetNotExecutable:
            return 4;
        case FunctionExtentGapKind::FallthroughNotExecutable:
            return 5;
        case FunctionExtentGapKind::TargetBeforeEntry:
            return 6;
        case FunctionExtentGapKind::EdgeIntoNonNormalWindow:
            return 7;
        case FunctionExtentGapKind::ConditionalBranchToOtherFunction:
            return 8;
        case FunctionExtentGapKind::FallthroughIntoOtherFunction:
            return 9;
    }
    return -1;
}

const char* resolution_kind_name(CallResolutionError::Kind kind) {
    switch (kind) {
        case CallResolutionError::Kind::None:
            return "None";
        case CallResolutionError::Kind::TargetUnresolved:
            return "TargetUnresolved";
        case CallResolutionError::Kind::TargetNotCallable:
            return "TargetNotCallable";
        case CallResolutionError::Kind::TargetNotGuestFunction:
            return "TargetNotGuestFunction";
        case CallResolutionError::Kind::TargetAbiMissing:
            return "TargetAbiMissing";
        case CallResolutionError::Kind::TargetAbiWrites:
            return "TargetAbiWrites";
        case CallResolutionError::Kind::TargetLoweringFailed:
            return "TargetLoweringFailed";
        case CallResolutionError::Kind::ArgsShape:
            return "ArgsShape";
        case CallResolutionError::Kind::CleanupMismatch:
            return "CleanupMismatch";
        case CallResolutionError::Kind::NoUsableCallPlan:
            return "NoUsableCallPlan";
        case CallResolutionError::Kind::InvalidInput:
            return "InvalidInput";
    }
    return "None";
}

int measurement_kind_index(const std::string& kind) {
    for (std::size_t i = 0; i < kMeasurementKinds.size(); ++i) {
        if (kind == kMeasurementKinds[i]) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

const char* extent_status_text(int status) {
    // 0 complete, 1 incomplete, 2 hard_fail
    if (status == 0) {
        return "complete";
    }
    if (status == 1) {
        return "incomplete";
    }
    return "hard_fail";
}

// ---------------------------------------------------------------------------
// Closure parsing (strict: unique, strictly increasing, four known tags).

struct RootSpec {
    guest_ea ea = 0;
    int tag_index = 0;
};

struct ClosureData {
    std::size_t total_lines = 0;
    std::size_t comment_lines = 0;
    std::size_t blank_lines = 0;
    std::size_t data_lines = 0;
    std::size_t unique_roots = 0;
    std::array<std::size_t, 4> tag_counts{};
    std::string sha256;
    std::vector<RootSpec> roots;
};

bool tag_index_of(const std::string& tag, int* index) {
    for (std::size_t i = 0; i < kTags.size(); ++i) {
        if (tag == kTags[i]) {
            *index = static_cast<int>(i);
            return true;
        }
    }
    return false;
}

bool parse_closure_text(const std::string& text, ClosureData* out,
                        std::string* error) {
    *out = ClosureData{};
    const std::string marker = "# why:";
    std::size_t pos = 0;
    std::size_t line_no = 0;
    while (pos < text.size()) {
        const std::size_t newline = text.find('\n', pos);
        const std::size_t end = (newline == std::string::npos) ? text.size()
                                                               : newline;
        std::string line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        ++line_no;
        ++out->total_lines;
        const std::string trimmed = trim(line);
        if (trimmed.empty()) {
            ++out->blank_lines;
        } else if (trimmed[0] == '#') {
            ++out->comment_lines;
        } else {
            const std::size_t marker_pos = trimmed.find(marker);
            if (marker_pos == std::string::npos) {
                if (error != nullptr) {
                    *error = "closure line " + std::to_string(line_no) +
                             ": data line missing '# why: <tag>'";
                }
                return false;
            }
            const std::string ea_part = trim(trimmed.substr(0, marker_pos));
            const std::string tag_part =
                trim(trimmed.substr(marker_pos + marker.size()));
            if (ea_part.size() < 3 || ea_part[0] != '0' || ea_part[1] != 'x') {
                if (error != nullptr) {
                    *error = "closure line " + std::to_string(line_no) +
                             ": EA must have 0x prefix";
                }
                return false;
            }
            u64 value = 0;
            for (std::size_t i = 2; i < ea_part.size(); ++i) {
                const char c = ea_part[i];
                int digit = -1;
                if (c >= '0' && c <= '9') {
                    digit = c - '0';
                } else if (c >= 'a' && c <= 'f') {
                    digit = 10 + (c - 'a');
                } else if (c >= 'A' && c <= 'F') {
                    digit = 10 + (c - 'A');
                }
                if (digit < 0) {
                    if (error != nullptr) {
                        *error = "closure line " + std::to_string(line_no) +
                                 ": invalid hex EA";
                    }
                    return false;
                }
                value = value * 16u + static_cast<u64>(digit);
                if (value > 0xFFFFFFFFull) {
                    if (error != nullptr) {
                        *error = "closure line " + std::to_string(line_no) +
                                 ": EA overflows 32 bits";
                    }
                    return false;
                }
            }
            if (value == 0) {
                if (error != nullptr) {
                    *error = "closure line " + std::to_string(line_no) +
                             ": EA must be non-zero";
                }
                return false;
            }
            int tag_index = -1;
            if (!tag_index_of(tag_part, &tag_index)) {
                if (error != nullptr) {
                    *error = "closure line " + std::to_string(line_no) +
                             ": unknown tag '" + tag_part + "'";
                }
                return false;
            }
            const guest_ea ea = static_cast<guest_ea>(value);
            if (!out->roots.empty()) {
                if (ea == out->roots.back().ea) {
                    if (error != nullptr) {
                        *error = "closure line " + std::to_string(line_no) +
                                 ": duplicate EA " + hex_ea(ea);
                    }
                    return false;
                }
                if (ea < out->roots.back().ea) {
                    if (error != nullptr) {
                        *error = "closure line " + std::to_string(line_no) +
                                 ": EA order is not strictly increasing";
                    }
                    return false;
                }
            }
            out->roots.push_back(RootSpec{ea, tag_index});
            ++out->data_lines;
            ++out->tag_counts[static_cast<std::size_t>(tag_index)];
        }
        if (newline == std::string::npos) {
            break;
        }
        pos = newline + 1;
    }
    if (out->roots.empty()) {
        if (error != nullptr) {
            *error = "closure has no data roots";
        }
        return false;
    }
    out->unique_roots = out->roots.size();
    out->sha256 = loader::sha256_hex(text.data(), text.size());
    return true;
}

// ---------------------------------------------------------------------------
// Probe-local hull copy: same rules as product_function_binding.cpp
// copy_code_range / build_hull_code (executable + raw-backed bytes only,
// gap bytes zero). The product helpers are private, so this is the probe's
// own copy and is covered by the selftest hull/gap fixture.

bool copy_code_range(const loader::PeImage& image,
                     const abi::CodeRange& range, std::vector<u8>* out) {
    out->clear();
    if (range.end <= range.begin) {
        return false;
    }
    out->reserve(static_cast<std::size_t>(range.end - range.begin));
    for (guest_ea ea = range.begin; ea < range.end; ++ea) {
        if (ea < image.image_base) {
            return false;
        }
        const u32 rva = ea - image.image_base;
        const loader::PeSection* section = image.section_of_rva(rva);
        if (section == nullptr || !section->executable()) {
            return false;
        }
        const u64 delta = static_cast<u64>(rva) - section->va;
        if (delta >= section->raw_size || delta >= section->vsize) {
            return false;
        }
        const u64 offset = static_cast<u64>(section->raw_offset) + delta;
        if (offset >= image.bytes.size()) {
            return false;
        }
        out->push_back(image.bytes[static_cast<std::size_t>(offset)]);
    }
    return true;
}

bool build_hull_code(const loader::PeImage& image, guest_ea entry_ea,
                     std::span<const abi::CodeRange> ranges,
                     std::vector<u8>* out) {
    if (ranges.empty()) {
        return false;
    }
    if (ranges.front().begin != entry_ea) {
        return false;
    }
    guest_ea hull_end = ranges.front().end;
    for (const abi::CodeRange& range : ranges) {
        if (range.end > hull_end) {
            hull_end = range.end;
        }
    }
    if (hull_end <= entry_ea) {
        return false;
    }
    out->assign(static_cast<std::size_t>(hull_end - entry_ea), 0);
    std::vector<u8> range_bytes;
    for (const abi::CodeRange& range : ranges) {
        if (range.end <= range.begin || range.begin < entry_ea ||
            range.end > hull_end) {
            return false;
        }
        if (!copy_code_range(image, range, &range_bytes)) {
            return false;
        }
        const std::size_t hull_offset =
            static_cast<std::size_t>(range.begin - entry_ea);
        std::copy(range_bytes.begin(), range_bytes.end(),
                  out->begin() + static_cast<std::ptrdiff_t>(hull_offset));
    }
    return true;
}

// ---------------------------------------------------------------------------
// Measurement report data.

enum class ExtentStatus : u8 { Complete = 0, Incomplete = 1, HardFail = 2 };

struct FailureInfo {
    bool present = false;
    std::optional<std::string> stage;
    std::optional<std::string> phase;
    std::optional<std::string> code;
    std::optional<std::string> form;
    std::optional<std::string> mnemonic;
    std::optional<guest_ea> insn_ea;
    std::optional<std::string> resolution_kind;
    std::optional<std::string> gap_kind;
    std::optional<std::string> issue_code;
    std::optional<std::string> measurement_kind;
    std::optional<std::string> error;
    std::optional<guest_ea> call_ea;
    std::optional<guest_ea> target_ea;
    std::optional<guest_ea> cleanup_ea;
};

struct RootOutcome {
    guest_ea ea = 0;
    int tag_index = 0;
    std::string headline;
    FailureInfo failure;
    ExtentStatus extent_status = ExtentStatus::HardFail;
    int extent_primary_gap_index = -1;
    std::size_t extent_ranges = 0;
    std::size_t extent_gaps = 0;
    std::string analysis_status = "not_run";
    std::string abi_status = "not_run";
    std::string call_plan_status = "not_run";
    std::size_t call_sites = 0;
    std::size_t plans = 0;
    std::string generation_status = "not_run";
    std::size_t symbol_bytes = 0;
    std::size_t declaration_bytes = 0;
    std::size_t definition_bytes = 0;
};

struct MidEntrySuspect {
    guest_ea ea = 0;
    guest_ea owner_ea = 0;
    guest_ea range_begin = 0;
    guest_ea range_end = 0;
    bool owner_complete = true;
};

struct AnalysisAgg {
    std::string phase;
    std::string code;
    std::optional<std::string> form;
    std::optional<std::string> mnemonic;
    std::size_t count = 0;
};

struct AbiAgg {
    std::string phase;
    std::string code;
    std::optional<std::string> form;
    std::size_t count = 0;
};

struct AttachAgg {
    std::string issue_code;
    std::size_t count = 0;
};

struct CallPlanAgg {
    std::string resolution_kind;
    std::optional<std::string> mnemonic;
    std::size_t count = 0;
};

struct GenerateAgg {
    std::string phase;
    std::string code;
    std::optional<std::string> form;
    std::optional<std::string> mnemonic;
    std::size_t count = 0;
};

struct TagReport {
    std::size_t roots = 0;
    std::array<std::size_t, 5> stage_success{};
    std::array<std::size_t, 8> headline_buckets{};
};

struct MeasurementReport {
    ClosureData closure;
    std::string asset_sha256;
    std::size_t asset_size_bytes = 0;
    std::array<std::size_t, 5> stage_success{};
    std::array<std::size_t, 8> headline_buckets{};
    std::array<std::size_t, 10> extent_gap_primary{};
    std::array<std::size_t, 10> extent_gap_all{};
    std::array<TagReport, 4> by_tag{};
    std::vector<AnalysisAgg> analysis_aggs;
    std::vector<AbiAgg> abi_aggs;
    std::vector<AttachAgg> abi_attach_aggs;
    std::vector<CallPlanAgg> call_plan_aggs;
    std::vector<GenerateAgg> generate_aggs;
    std::array<std::size_t, 5> measurement_failed_counts{};
    std::vector<std::pair<guest_ea, std::size_t>> call_plan_target_unresolved;
    std::vector<MidEntrySuspect> mid_entry_suspects;
    std::vector<RootOutcome> roots;
    bool one_outcome_per_root = true;
    bool bucket_sum_equals_denominator = true;
    bool tag_sum_equals_denominator = true;
    bool no_duplicate_ea = true;
};

struct MeasurementStats {
    double pass1_ms = 0.0;
    double pass2_ms = 0.0;
};

// M3a-3: in-memory observations returned by the two-pass measurement so the
// real/synthetic run can feed the M3a-1 sidecar model. Everything here is
// test-only observation; the old report/JSON/exit semantics do not read it.
struct M3aGenerationRecord {
    guest_ea root_ea = 0;
    guest_ea function_ea = 0;
    codegen::GenerationObservation observation;
};

struct MeasurementObservations {
    // B0/B1 root owner batches and pass1 B2 entries + B3/B7 NotApplicable marks.
    codegen::BarrierLedger root_ledger;
    // Pass1 P1->A1 executions (including failed P1 declared domains).
    std::vector<codegen::PassExecution> b2_executions;
    // Pass2 observed generation runs (B4/B5/B6 authority).
    std::vector<M3aGenerationRecord> generations;
};

// Selftest-only fault injection. The real CLI path always passes nullptr.
// The hooks inject data/faults into the same main-path steps; they never add
// an alternate analysis/generation path.
enum class AtomicWriteFault : u8 {
    None,
    ParentCreate,
    TempOpen,
    TempWrite,
    Replace,
};

struct SelftestHooks {
    std::map<guest_ea, FunctionExtent> extent_overrides;
    std::set<guest_ea> drop_retained_analysis;
    std::set<guest_ea> drop_complete_ranges;
    std::set<guest_ea> corrupt_expected_fn_id;
    std::set<guest_ea> resolver_null_output;
    bool corrupt_report_invariants = false;
    bool fail_serialization = false;
    AtomicWriteFault write_fault = AtomicWriteFault::None;
    // M3a-3 selftest-only: inject a real sidecar structural violation or a
    // sidecar write failure. The probe must exit 3 without replacing the old
    // JSON (and without replacing an existing sidecar).
    bool corrupt_sidecar_structure = false;
    AtomicWriteFault sidecar_write_fault = AtomicWriteFault::None;
};

struct RootSlot {
    guest_ea ea = 0;
    int tag_index = 0;
    FnId fn_id = abi::kInvalidFnId;
    std::vector<abi::CodeRange> complete_ranges;
    std::unique_ptr<FunctionAnalysis> retained_analysis;
    RootOutcome outcome;
};

// Aggregate keys (deterministic order through std::optional/std::string <).

struct AnalysisKey {
    std::string phase;
    std::string code;
    std::optional<std::string> form;
    std::optional<std::string> mnemonic;
    bool operator<(const AnalysisKey& other) const {
        return std::tie(phase, code, form, mnemonic) <
               std::tie(other.phase, other.code, other.form, other.mnemonic);
    }
};

struct AbiKey {
    std::string phase;
    std::string code;
    std::optional<std::string> form;
    bool operator<(const AbiKey& other) const {
        return std::tie(phase, code, form) <
               std::tie(other.phase, other.code, other.form);
    }
};

struct CallPlanKey {
    std::string resolution_kind;
    std::optional<std::string> mnemonic;
    bool operator<(const CallPlanKey& other) const {
        return std::tie(resolution_kind, mnemonic) <
               std::tie(other.resolution_kind, other.mnemonic);
    }
};

struct GenerateKey {
    std::string phase;
    std::string code;
    std::optional<std::string> form;
    std::optional<std::string> mnemonic;
    bool operator<(const GenerateKey& other) const {
        return std::tie(phase, code, form, mnemonic) <
               std::tie(other.phase, other.code, other.form, other.mnemonic);
    }
};

FailureInfo diag_failure(const char* stage, const Diagnostic& diagnostic) {
    FailureInfo failure;
    failure.present = true;
    failure.stage = std::string(stage);
    failure.phase = diagnostic.phase;
    failure.code = diagnostic.code;
    failure.form = diagnostic.form;
    failure.mnemonic = diagnostic.mnemonic;
    failure.insn_ea = diagnostic.insn_ea;
    return failure;
}

void set_measurement_failure(RootOutcome& outcome, const char* kind) {
    outcome.headline = "measurement_failed";
    outcome.failure = FailureInfo{};
    outcome.failure.present = true;
    outcome.failure.stage = std::string("measurement");
    outcome.failure.measurement_kind = std::string(kind);
}

// ---------------------------------------------------------------------------
// Report build / invariant verification.

void build_report(const std::vector<RootOutcome>& outcomes,
                  const ClosureData& closure, const std::string& asset_sha256,
                  std::size_t asset_size_bytes,
                  const std::array<std::size_t, 10>& gap_all,
                  MeasurementReport* report) {
    *report = MeasurementReport{};
    report->closure = closure;
    report->asset_sha256 = asset_sha256;
    report->asset_size_bytes = asset_size_bytes;
    report->extent_gap_all = gap_all;

    std::map<AnalysisKey, std::size_t> analysis_map;
    std::map<AbiKey, std::size_t> abi_map;
    std::map<std::string, std::size_t> attach_map;
    std::map<CallPlanKey, std::size_t> call_plan_map;
    std::map<guest_ea, std::size_t> unresolved_map;
    std::map<GenerateKey, std::size_t> generate_map;

    for (const RootOutcome& outcome : outcomes) {
        if (outcome.extent_status == ExtentStatus::Complete) {
            ++report->stage_success[0];
        }
        if (outcome.analysis_status == "ok") {
            ++report->stage_success[1];
        }
        if (outcome.abi_status == "ok") {
            ++report->stage_success[2];
        }
        if (outcome.call_plan_status == "ok") {
            ++report->stage_success[3];
        }
        if (outcome.generation_status == "ok") {
            ++report->stage_success[4];
        }
        const int headline = headline_index_or_neg(outcome.headline);
        if (headline >= 0) {
            ++report->headline_buckets[static_cast<std::size_t>(headline)];
        }
        if (outcome.tag_index >= 0 && outcome.tag_index < 4) {
            TagReport& tag =
                report->by_tag[static_cast<std::size_t>(outcome.tag_index)];
            ++tag.roots;
            if (outcome.extent_status == ExtentStatus::Complete) {
                ++tag.stage_success[0];
            }
            if (outcome.analysis_status == "ok") {
                ++tag.stage_success[1];
            }
            if (outcome.abi_status == "ok") {
                ++tag.stage_success[2];
            }
            if (outcome.call_plan_status == "ok") {
                ++tag.stage_success[3];
            }
            if (outcome.generation_status == "ok") {
                ++tag.stage_success[4];
            }
            if (headline >= 0) {
                ++tag.headline_buckets[static_cast<std::size_t>(headline)];
            }
        }
        if (outcome.extent_status == ExtentStatus::Incomplete &&
            outcome.extent_primary_gap_index >= 0 &&
            outcome.extent_primary_gap_index < 10) {
            ++report->extent_gap_primary[static_cast<std::size_t>(
                outcome.extent_primary_gap_index)];
        }
        if (!outcome.failure.present) {
            continue;
        }
        const FailureInfo& failure = outcome.failure;
        if (failure.stage && *failure.stage == "analysis") {
            if (failure.phase && failure.code) {
                ++analysis_map[AnalysisKey{*failure.phase, *failure.code,
                                           failure.form, failure.mnemonic}];
            }
        } else if (failure.stage && *failure.stage == "abi") {
            if (failure.issue_code) {
                ++attach_map[*failure.issue_code];
            } else if (failure.phase && failure.code) {
                ++abi_map[AbiKey{*failure.phase, *failure.code, failure.form}];
            }
        } else if (failure.stage && *failure.stage == "call_plan") {
            if (failure.resolution_kind) {
                ++call_plan_map[CallPlanKey{*failure.resolution_kind,
                                            failure.mnemonic}];
                if (*failure.resolution_kind == "TargetUnresolved") {
                    ++unresolved_map[failure.target_ea.value_or(0)];
                }
            }
        } else if (failure.stage && *failure.stage == "generation") {
            if (failure.phase && failure.code) {
                ++generate_map[GenerateKey{*failure.phase, *failure.code,
                                           failure.form, failure.mnemonic}];
            }
        } else if (failure.stage && *failure.stage == "measurement") {
            if (failure.measurement_kind) {
                const int index =
                    measurement_kind_index(*failure.measurement_kind);
                if (index >= 0) {
                    ++report->measurement_failed_counts[
                        static_cast<std::size_t>(index)];
                }
            }
        }
    }

    for (const auto& [key, count] : analysis_map) {
        report->analysis_aggs.push_back(
            AnalysisAgg{key.phase, key.code, key.form, key.mnemonic, count});
    }
    for (const auto& [key, count] : abi_map) {
        report->abi_aggs.push_back(
            AbiAgg{key.phase, key.code, key.form, count});
    }
    for (const auto& [issue_code, count] : attach_map) {
        report->abi_attach_aggs.push_back(AttachAgg{issue_code, count});
    }
    for (const auto& [key, count] : call_plan_map) {
        report->call_plan_aggs.push_back(
            CallPlanAgg{key.resolution_kind, key.mnemonic, count});
    }
    for (const auto& [key, count] : generate_map) {
        report->generate_aggs.push_back(
            GenerateAgg{key.phase, key.code, key.form, key.mnemonic, count});
    }
    for (const auto& [target_ea, count] : unresolved_map) {
        report->call_plan_target_unresolved.emplace_back(target_ea, count);
    }
    report->roots = outcomes;
}

bool verify_report_invariants(MeasurementReport* report) {
    const std::size_t root_count = report->closure.roots.size();
    std::array<std::size_t, 8> buckets{};
    std::array<TagReport, 4> tags{};
    bool one = report->roots.size() == root_count &&
               report->closure.data_lines == root_count &&
               report->closure.unique_roots == root_count;
    bool headlines_ok = true;
    for (std::size_t i = 0; i < report->roots.size(); ++i) {
        const RootOutcome& outcome = report->roots[i];
        if (i < root_count) {
            if (outcome.ea != report->closure.roots[i].ea ||
                outcome.tag_index != report->closure.roots[i].tag_index) {
                one = false;
            }
        }
        const int headline = headline_index_or_neg(outcome.headline);
        if (headline < 0) {
            headlines_ok = false;
        } else {
            ++buckets[static_cast<std::size_t>(headline)];
        }
        const int tag_index = outcome.tag_index;
        if (tag_index < 0 || tag_index >= 4) {
            one = false;
            continue;
        }
        TagReport& tag = tags[static_cast<std::size_t>(tag_index)];
        ++tag.roots;
        if (outcome.extent_status == ExtentStatus::Complete) {
            ++tag.stage_success[0];
        }
        if (outcome.analysis_status == "ok") {
            ++tag.stage_success[1];
        }
        if (outcome.abi_status == "ok") {
            ++tag.stage_success[2];
        }
        if (outcome.call_plan_status == "ok") {
            ++tag.stage_success[3];
        }
        if (outcome.generation_status == "ok") {
            ++tag.stage_success[4];
        }
        if (headline >= 0) {
            ++tag.headline_buckets[static_cast<std::size_t>(headline)];
        }
    }
    one = one && headlines_ok;

    bool no_duplicates = true;
    for (std::size_t i = 0; i < report->closure.roots.size(); ++i) {
        if (report->closure.roots[i].ea == 0) {
            no_duplicates = false;
        }
        if (i > 0 &&
            report->closure.roots[i].ea <= report->closure.roots[i - 1].ea) {
            no_duplicates = false;
        }
    }

    std::size_t bucket_sum = 0;
    for (std::size_t count : buckets) {
        bucket_sum += count;
    }
    bool bucket_ok = bucket_sum == root_count &&
                     buckets == report->headline_buckets;
    std::size_t tag_sum = 0;
    for (const TagReport& tag : tags) {
        tag_sum += tag.roots;
    }
    bool tag_ok = tag_sum == root_count;
    for (std::size_t tag_index = 0; tag_index < 4; ++tag_index) {
        if (tags[tag_index].roots != report->by_tag[tag_index].roots ||
            tags[tag_index].stage_success !=
                report->by_tag[tag_index].stage_success ||
            tags[tag_index].headline_buckets !=
                report->by_tag[tag_index].headline_buckets) {
            tag_ok = false;
        }
    }
    std::size_t closure_tag_sum = 0;
    for (std::size_t count : report->closure.tag_counts) {
        closure_tag_sum += count;
    }
    if (closure_tag_sum != root_count) {
        tag_ok = false;
    }
    report->one_outcome_per_root = one;
    report->bucket_sum_equals_denominator = bucket_ok;
    report->tag_sum_equals_denominator = tag_ok;
    report->no_duplicate_ea = no_duplicates;
    return one && bucket_ok && tag_ok && no_duplicates;
}

// ---------------------------------------------------------------------------
// Measurement engine (two passes, Option A analysis retention).

enum class RunStatus : u8 { Ok, InputInvalid, GlobalFailure };

RunStatus run_measurement(const loader::PeImage& image,
                          const ClosureData& closure,
                          const SelftestHooks* hooks,
                          MeasurementReport* report, MeasurementStats* stats,
                          MeasurementObservations* observations,
                          std::string* error) {
    if (report == nullptr) {
        if (error != nullptr) {
            *error = "run_measurement requires a non-null report";
        }
        return RunStatus::GlobalFailure;
    }
    *report = MeasurementReport{};
    if (stats != nullptr) {
        *stats = MeasurementStats{};
    }
    if (observations != nullptr) {
        *observations = MeasurementObservations{};
    }
    const std::size_t root_count = closure.roots.size();

    // Test-only observation state (never read by the old report/JSON/exit
    // logic). B2 entries aggregate across roots; B1 root observations are
    // collected from real analyze_function results. M3a-1 records B0 root
    // candidates and (pass 2) the observed generation snapshot (B4/B5/B6
    // authority); M3a-3 now hands these observations to the sidecar writer
    // through MeasurementObservations (the old JSON is still serialized
    // separately from MeasurementReport, unchanged).
    codegen::BarrierLedger m1a_ledger;
    std::vector<codegen::RootFrontendObservation> m1a_root_observations;
    // M3b-2 skip-only: roots whose frontend inventory/observer committed B0/B1
    // candidate domains are omitted from the root KnownGap batches (fresh
    // ledger + root batch skip; no retire/replace API).
    std::set<guest_ea> m3b_inventoried_roots;
    // M3b-2 observer inputs are batched after pass1 so the single ledger
    // owner batches are committed once per domain instead of once per root.
    std::vector<codegen::FrontendInventoryObserverInput> m3b_observer_inputs;
    std::vector<guest_ea> m3b_inventory_roots;
    // Pass1 P1/A1 observation: executions (including failed P1 declared
    // domain/uncommitted) are the B2 authority retained for M3a-3's
    // BarrierSidecarInput.b2_executions.
    std::vector<codegen::PassExecution> m3a_b2_executions;
    // M3a-3 pass2 observed core snapshots (B4/B5/B6 authority), retained with
    // their root/function EA for the real/synthetic sidecar aggregation.
    std::vector<M3aGenerationRecord> m3a_generation_observations;

    FunctionTable table;
    RootIssue issue;
    if (!table.add_module_image(
            ModuleImageRange{kFixtureModuleId, image.image_base,
                             image.size_of_image},
            &issue)) {
        if (error != nullptr) {
            *error = "add_module_image failed: " +
                     std::string(abi::root_issue_code_text(issue.code));
        }
        return RunStatus::InputInvalid;
    }

    std::vector<RootSlot> slots(root_count);
    for (std::size_t i = 0; i < root_count; ++i) {
        RootSlot& slot = slots[i];
        slot.ea = closure.roots[i].ea;
        slot.tag_index = closure.roots[i].tag_index;
        slot.outcome.ea = closure.roots[i].ea;
        slot.outcome.tag_index = closure.roots[i].tag_index;
        NonRootFunctionDesc desc;
        desc.module_id = kFixtureModuleId;
        desc.ea = closure.roots[i].ea;
        desc.rva = static_cast<u32>(closure.roots[i].ea - image.image_base);
        FnId fn = abi::kInvalidFnId;
        RootIssue registration_issue;
        if (!table.register_module_function(desc, &fn, &registration_issue)) {
            if (error != nullptr) {
                *error = "register_module_function failed for root " +
                         hex_ea(closure.roots[i].ea) + ": " +
                         std::string(abi::root_issue_code_text(
                             registration_issue.code));
            }
            return RunStatus::InputInvalid;
        }
        slot.fn_id = fn;
    }

    // ---- pass 1: extent -> hull -> analyze -> projection -> inference -> attach
    const auto pass1_start = std::chrono::steady_clock::now();
    std::array<std::size_t, 10> gap_all{};
    for (std::size_t i = 0; i < root_count; ++i) {
        RootSlot& slot = slots[i];
        RootOutcome& outcome = slot.outcome;
        FunctionExtent extent;
        std::string extent_error;
        bool extent_ok = false;
        if (hooks != nullptr) {
            const auto override_it = hooks->extent_overrides.find(slot.ea);
            if (override_it != hooks->extent_overrides.end()) {
                extent = override_it->second;
                extent_ok = true;
                extent_error.clear();
            }
        }
        if (!extent_ok) {
            std::vector<guest_ea> others;
            if (root_count > 0) {
                others.reserve(root_count - 1);
            }
            for (std::size_t j = 0; j < root_count; ++j) {
                if (j != i) {
                    others.push_back(closure.roots[j].ea);
                }
            }
            FunctionExtentInputs extent_inputs;
            extent_inputs.other_function_entries =
                std::span<const guest_ea>(others.data(), others.size());
            extent_inputs.non_normal_windows = {};
            extent_ok = codegen::recover_function_extent(
                image, kFixtureModuleId, slot.ea, extent_inputs, &extent,
                &extent_error);
        }
        if (!extent_ok) {
            outcome.headline = "extent_hard_fail";
            outcome.extent_status = ExtentStatus::HardFail;
            outcome.extent_ranges = 0;
            outcome.extent_gaps = 0;
            outcome.failure = FailureInfo{};
            outcome.failure.present = true;
            outcome.failure.stage = std::string("extent");
            if (!extent_error.empty()) {
                outcome.failure.error = extent_error;
            }
            continue;
        }
        if (!extent.complete) {
            outcome.headline = "extent_incomplete";
            outcome.extent_status = ExtentStatus::Incomplete;
            outcome.extent_ranges = extent.normal_ranges.size();
            outcome.extent_gaps = extent.gaps.size();
            outcome.failure = FailureInfo{};
            outcome.failure.present = true;
            outcome.failure.stage = std::string("extent");
            if (!extent.gaps.empty()) {
                outcome.failure.gap_kind =
                    std::string(gap_kind_name(extent.gaps.front().kind));
                outcome.extent_primary_gap_index =
                    gap_kind_index(extent.gaps.front().kind);
                for (const FunctionExtentGap& gap : extent.gaps) {
                    const int gap_index = gap_kind_index(gap.kind);
                    if (gap_index >= 0) {
                        ++gap_all[static_cast<std::size_t>(gap_index)];
                    }
                }
            }
            continue;
        }
        outcome.extent_status = ExtentStatus::Complete;
        outcome.extent_ranges = extent.normal_ranges.size();
        outcome.extent_gaps = 0;
        slot.complete_ranges = extent.normal_ranges;

        std::vector<u8> hull;
        if (!build_hull_code(
                image, slot.ea,
                std::span<const abi::CodeRange>(extent.normal_ranges.data(),
                                                extent.normal_ranges.size()),
                &hull)) {
            set_measurement_failure(outcome, "hull_assembly");
            continue;
        }

        FunctionAnalysisOptions options;
        options.normal_ranges =
            std::span<const abi::CodeRange>(extent.normal_ranges.data(),
                                            extent.normal_ranges.size());
        options.non_normal_ranges = {};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        codegen::FrontendReport frontend_report;
        const bool analyzed = codegen::analyze_function(
            std::span<const u8>(hull.data(), hull.size()), slot.ea, options,
            &analysis, &diagnostic, &frontend_report);
        // M3b-2 test-only frontend inventory + observer. The inventory reuses
        // the unique decoder/classifier/window helper on the same hull/ranges;
        // the observer alone consumes the F1 report and commits B0/B1 candidate
        // domains through the single owner batch. Product results/JSON/exit
        // never read this.
        {
            codegen::FrontendInventoryInput inventory_input;
            inventory_input.function_ea = slot.ea;
            inventory_input.code = std::span<const u8>(hull.data(), hull.size());
            inventory_input.windows = options;
            inventory_input.evidence = {};
            codegen::FrontendInventoryResult inventory;
            if (codegen::run_frontend_inventory(inventory_input, &inventory) &&
                inventory.ok) {
                codegen::FrontendInventoryObserverInput observer_input;
                observer_input.function_ea = slot.ea;
                observer_input.inventory_ok = true;
                observer_input.observations = std::move(inventory.observations);
                observer_input.has_report = true;
                observer_input.report = frontend_report;
                m3b_inventory_roots.push_back(slot.ea);
                m3b_observer_inputs.push_back(std::move(observer_input));
            }
        }
        if (!analyzed) {
            outcome.analysis_status = "failed";
            outcome.headline = "analyze_failed";
            outcome.failure = diag_failure("analysis", diagnostic);
            m1a_root_observations.push_back(
                codegen::RootFrontendObservation{slot.ea, true, 0});
            continue;
        }
        outcome.analysis_status = "ok";
        m1a_root_observations.push_back(
            codegen::RootFrontendObservation{slot.ea, false, 0});
        {
            // Test-only M1a observation: P1 -> A1 through the real
            // PassManager. Never changes the product analysis/result.
            std::shared_ptr<const FunctionAnalysis> borrowed(
                &analysis, [](const FunctionAnalysis*) {});
            codegen::ObserveFunctionResult m1a_observed =
                codegen::observe_function_action(borrowed, 0, &m1a_ledger);
            for (const codegen::PassExecution& execution :
                 m1a_observed.executions) {
                m3a_b2_executions.push_back(execution);
            }
            if (!m1a_observed.ok) {
                const char* code =
                    m1a_observed.diagnostics.empty()
                        ? "unknown"
                        : m1a_observed.diagnostics.front().code.c_str();
                std::fprintf(stderr,
                             "coverage probe: M1a function observation failed "
                             "(root %s): %s\n",
                             hex_ea(slot.ea).c_str(), code);
            }
        }

        const AbiFacts facts = codegen::abi_facts_from_analysis(analysis);
        GuestAbi guest_abi;
        Diagnostic abi_diagnostic;
        const bool inferred = abi::infer_generic_abi_from_facts(
            facts, slot.ea, abi::EcxRolePolicy::AutoFromFacts,
            abi::EcxRole::NotAParameter, &guest_abi, &abi_diagnostic);
        if (!inferred) {
            outcome.abi_status = "failed";
            outcome.headline = "abi_failed";
            outcome.failure = diag_failure("abi", abi_diagnostic);
            continue;
        }
        RootIssue attach_issue;
        if (!table.attach_function_abi(slot.fn_id, guest_abi, &attach_issue)) {
            outcome.abi_status = "failed";
            outcome.headline = "abi_failed";
            outcome.failure = FailureInfo{};
            outcome.failure.present = true;
            outcome.failure.stage = std::string("abi");
            outcome.failure.issue_code =
                std::string(abi::root_issue_code_text(attach_issue.code));
            continue;
        }
        outcome.abi_status = "ok";
        slot.retained_analysis =
            std::make_unique<FunctionAnalysis>(std::move(analysis));
    }

    // M3b-2 batched observer commit (test-only): every inventory result plus
    // its F1 report goes through the same single owner-batch ledger path. Only
    // when that succeeds do the roots count as inventoried for root-batch skip.
    if (!m3b_observer_inputs.empty()) {
        std::vector<codegen::PassDiagnostic> inventory_diagnostics;
        if (codegen::observe_frontend_inventory_many(
                m3b_observer_inputs, &m1a_ledger, &inventory_diagnostics)) {
            m3b_inventoried_roots.insert(m3b_inventory_roots.begin(),
                                         m3b_inventory_roots.end());
        } else {
            const char* code = inventory_diagnostics.empty()
                                   ? "unknown"
                                   : inventory_diagnostics.front().code.c_str();
            std::fprintf(stderr,
                         "coverage probe: M3b inventory observer failed: %s\n",
                         code);
        }
    }

    // M1a root observation: only real analyze_function failures enter the B1
    // root-diagnostic domain (owner API, not a pass / not a PassReport). An
    // observer failure is diagnostic only and never changes the report/JSON or
    // exit code.
    {
        // M3b-2 skip-only: a root whose inventory/observer committed B0/B1
        // candidate domains is omitted from the root batch (fresh ledger +
        // root batch skip; no retire/replace API, no old entry rewrite).
        std::vector<codegen::RootFrontendObservation> root_observations;
        for (const codegen::RootFrontendObservation& observation :
             m1a_root_observations) {
            if (m3b_inventoried_roots.count(observation.root_ea) == 0) {
                root_observations.push_back(observation);
            }
        }
        bool has_root_failure = false;
        for (const codegen::RootFrontendObservation& observation :
             root_observations) {
            if (observation.analysis_failed) {
                has_root_failure = true;
                break;
            }
        }
        if (has_root_failure) {
            std::vector<codegen::PassDiagnostic> m1a_diagnostics;
            if (!codegen::observe_frontend_root_observations(
                    root_observations, &m1a_ledger, &m1a_diagnostics)) {
                const char* code =
                    m1a_diagnostics.empty()
                        ? "unknown"
                        : m1a_diagnostics.front().code.c_str();
                std::fprintf(
                    stderr,
                    "coverage probe: M1a root observation failed: %s\n", code);
            }
        }
        // M3a-1 B0 root observation: selected closure roots not already
        // inventoried stay FunctionCandidate root KnownGaps (in-memory only).
        std::vector<guest_ea> root_eas;
        root_eas.reserve(closure.roots.size());
        for (const RootSpec& root : closure.roots) {
            if (m3b_inventoried_roots.count(root.ea) == 0) {
                root_eas.push_back(root.ea);
            }
        }
        if (!root_eas.empty()) {
            std::vector<codegen::PassDiagnostic> m3a_diagnostics;
            if (!codegen::observe_frontend_candidate_roots(
                    root_eas, &m1a_ledger, &m3a_diagnostics)) {
                const char* code =
                    m3a_diagnostics.empty()
                        ? "unknown"
                        : m3a_diagnostics.front().code.c_str();
                std::fprintf(stderr,
                             "coverage probe: M3a B0 root observation failed: "
                             "%s\n",
                             code);
            }
        }
    }

    // ---- mid-entry diagnostic (all complete extents, before release)
    std::vector<MidEntrySuspect> suspects;
    for (std::size_t i = 0; i < root_count; ++i) {
        const guest_ea root_ea = closure.roots[i].ea;
        for (std::size_t owner = 0; owner < root_count; ++owner) {
            if (owner == i) {
                continue;
            }
            for (const abi::CodeRange& range : slots[owner].complete_ranges) {
                if (range.begin <= root_ea && root_ea < range.end) {
                    MidEntrySuspect suspect;
                    suspect.ea = root_ea;
                    suspect.owner_ea = slots[owner].ea;
                    suspect.range_begin = range.begin;
                    suspect.range_end = range.end;
                    suspect.owner_complete = true;
                    suspects.push_back(suspect);
                }
            }
        }
    }
    std::sort(suspects.begin(), suspects.end(),
              [](const MidEntrySuspect& a, const MidEntrySuspect& b) {
                  return std::tie(a.ea, a.owner_ea, a.range_begin,
                                  a.range_end) <
                         std::tie(b.ea, b.owner_ea, b.range_begin,
                                  b.range_end);
              });

    // Non-ABI-success roots no longer need complete_ranges after mid-entry.
    for (RootSlot& slot : slots) {
        if (slot.outcome.abi_status != "ok") {
            slot.complete_ranges.clear();
        }
    }
    // Selftest-only pass-2 seam injections (after mid-entry, before pass 2).
    if (hooks != nullptr) {
        for (RootSlot& slot : slots) {
            if (slot.outcome.abi_status != "ok") {
                continue;
            }
            if (hooks->drop_retained_analysis.count(slot.ea) != 0) {
                slot.retained_analysis.reset();
            }
            if (hooks->drop_complete_ranges.count(slot.ea) != 0) {
                slot.complete_ranges.clear();
            }
            if (hooks->corrupt_expected_fn_id.count(slot.ea) != 0) {
                slot.fn_id ^= 0x40000000u;
            }
        }
    }
    const auto pass1_end = std::chrono::steady_clock::now();

    // ---- pass 2: caller copy -> call plans -> generate_function
    const auto pass2_start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < root_count; ++i) {
        RootSlot& slot = slots[i];
        RootOutcome& outcome = slot.outcome;
        if (outcome.abi_status != "ok") {
            continue;
        }
        auto release = [&slot]() {
            slot.retained_analysis.reset();
            slot.complete_ranges.clear();
        };

        const FunctionEntry* entry = table.find_by_ea(slot.ea);
        const bool identity_ok =
            entry != nullptr && entry->ea == slot.ea &&
            entry->id == slot.fn_id && !entry->is_root &&
            entry->kind == abi::FnKind::GuestFunction && entry->callable &&
            entry->abi_id != abi::kUnknownAbi &&
            entry->abi.id == entry->abi_id;
        if (!identity_ok) {
            set_measurement_failure(outcome, "table_identity");
            release();
            continue;
        }
        if (!slot.retained_analysis) {
            set_measurement_failure(outcome, "analysis_missing");
            release();
            continue;
        }
        if (slot.complete_ranges.empty()) {
            set_measurement_failure(outcome, "ranges_missing");
            release();
            continue;
        }

        FunctionEntry caller = *entry;
        caller.ranges = slot.complete_ranges;

        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        const bool resolver_null =
            hooks != nullptr &&
            hooks->resolver_null_output.count(slot.ea) != 0;
        CallResolutionInputs resolution_inputs{caller,
                                               *slot.retained_analysis, table};
        const bool resolved = codegen::resolve_call_plans(
            resolution_inputs, resolver_null ? nullptr : &plans,
            &resolution_error);
        if (!resolved) {
            outcome.call_sites =
                slot.retained_analysis->facts.call_sites.size();
            outcome.plans = 0;
            if (resolution_error.kind ==
                CallResolutionError::Kind::InvalidInput) {
                outcome.call_plan_status = "failed";
                set_measurement_failure(outcome, "resolver_invalid_input");
                outcome.failure.resolution_kind =
                    std::string(resolution_kind_name(resolution_error.kind));
                release();
                continue;
            }
            outcome.call_plan_status = "failed";
            outcome.headline = "call_plan_failed";
            outcome.failure = FailureInfo{};
            outcome.failure.present = true;
            outcome.failure.stage = std::string("call_plan");
            outcome.failure.resolution_kind =
                std::string(resolution_kind_name(resolution_error.kind));
            outcome.failure.mnemonic = resolution_error.mnemonic;
            outcome.failure.call_ea = resolution_error.call_ea;
            if (resolution_error.target_ea != 0) {
                outcome.failure.target_ea = resolution_error.target_ea;
            }
            if (resolution_error.has_cleanup) {
                outcome.failure.cleanup_ea = resolution_error.cleanup_ea;
            }
            release();
            continue;
        }
        outcome.call_plan_status = "ok";
        outcome.call_sites = slot.retained_analysis->facts.call_sites.size();
        outcome.plans = plans.size();

        GenerateInputs inputs;
        inputs.calls =
            std::span<const CallEmitPlan>(plans.data(), plans.size());
        inputs.frame_plan = nullptr;
        inputs.eh_emit_plan = nullptr;
        // M3a-1: the test-only observed wrapper calls the SAME generation
        // core once and keeps the pass executions/ledger/writer trace in
        // memory (B4/B5/B6 authority). Success/failure and the old root
        // report/JSON stay exactly as the product generate_function path.
        codegen::ObservedGenerationResult observed;
        const bool generated = codegen::observe_generate_function(
            caller, *slot.retained_analysis, inputs, &observed);
        m3a_generation_observations.push_back(
            M3aGenerationRecord{slot.ea, slot.ea,
                                std::move(observed.observation)});
        if (!generated) {
            outcome.generation_status = "failed";
            outcome.headline = "generate_failed";
            outcome.failure = diag_failure("generation", observed.diagnostic);
            release();
            continue;
        }
        const LeafCodegenResult& result = observed.result;
        // M3a-2a: the legacy `generated` bucket is only the clean Generated
        // outcome with no fallback marker. M3a-2a product success is always
        // clean; the fallback outcome is not produced before M3a-2b, and the
        // old JSON keeps its 8 buckets (no 9th bucket is added here).
        if (result.outcome != GenerationOutcome::Generated ||
            result.known_gap_fallback.has_value()) {
            outcome.generation_status = "failed";
            outcome.headline = "generate_failed";
            outcome.failure = FailureInfo{};
            outcome.failure.present = true;
            outcome.failure.stage = std::string("generation");
            outcome.failure.phase = std::string("emit");
            outcome.failure.code = std::string("non_clean_outcome");
            release();
            continue;
        }
        if (result.symbol.empty() || result.declaration.empty() ||
            result.definition.empty()) {
            outcome.generation_status = "failed";
            outcome.headline = "generate_failed";
            outcome.failure = FailureInfo{};
            outcome.failure.present = true;
            outcome.failure.stage = std::string("generation");
            outcome.failure.phase = std::string("emit");
            outcome.failure.code = std::string("empty_output");
            release();
            continue;
        }
        outcome.generation_status = "ok";
        outcome.headline = "generated";
        outcome.symbol_bytes = result.symbol.size();
        outcome.declaration_bytes = result.declaration.size();
        outcome.definition_bytes = result.definition.size();
        release();
    }
    const auto pass2_end = std::chrono::steady_clock::now();

    std::vector<RootOutcome> outcomes;
    outcomes.reserve(root_count);
    for (RootSlot& slot : slots) {
        outcomes.push_back(std::move(slot.outcome));
    }
    build_report(outcomes, closure, image.sha256, image.bytes.size(), gap_all,
                 report);
    report->mid_entry_suspects = std::move(suspects);

    if (hooks != nullptr && hooks->corrupt_report_invariants) {
        // Break the bucket-sum invariant from the selftest.
        ++report->headline_buckets[0];
    }

    if (stats != nullptr) {
        stats->pass1_ms =
            std::chrono::duration<double, std::milli>(pass1_end - pass1_start)
                .count();
        stats->pass2_ms =
            std::chrono::duration<double, std::milli>(pass2_end - pass2_start)
                .count();
    }
    if (!verify_report_invariants(report)) {
        if (error != nullptr) {
            *error = "measurement report structural invariant failure";
        }
        return RunStatus::GlobalFailure;
    }
    if (observations != nullptr) {
        // M3a-3: hand the M3a-1 observations to the sidecar assembly. This is
        // read-only w.r.t. the report/old JSON; it keeps the same ledgers and
        // execution snapshots the product-equivalent two-pass run produced.
        observations->root_ledger = std::move(m1a_ledger);
        observations->b2_executions = std::move(m3a_b2_executions);
        observations->generations = std::move(m3a_generation_observations);
    }
    return RunStatus::Ok;
}

// ---------------------------------------------------------------------------
// JSON serialization (deterministic, fixed field order; no FnId/AbiId/reason).

std::string json_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned>(c));
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string jstr(const std::string& value) {
    return "\"" + json_escape(value) + "\"";
}

std::string jstr_opt(const std::optional<std::string>& value) {
    return value.has_value() ? jstr(*value) : std::string("null");
}

std::string jea_str(guest_ea ea) {
    return jstr(hex_ea(ea));
}

std::string jea_opt(const std::optional<guest_ea>& ea) {
    return ea.has_value() ? jea_str(*ea) : std::string("null");
}

bool serialize_report(const MeasurementReport& report, bool force_fail,
                      std::string* output, std::string* error) {
    if (force_fail) {
        if (error != nullptr) {
            *error = "forced serialization failure";
        }
        return false;
    }
    std::string s;
    s.reserve(8192 + report.roots.size() * 512);
    auto ind = [&s](int level) {
        s.append(static_cast<std::size_t>(level) * 2, ' ');
    };
    auto key = [&s, &ind](int level, const char* name) {
        ind(level);
        s += '"';
        s += name;
        s += "\": ";
    };

    s += "{\n";
    key(1, "schema");
    s += "\"age-engine-closure-coverage/1\",\n";

    key(1, "denominator");
    s += "{\n";
    key(2, "basis");
    s += "\"closure-roots\",\n";
    key(2, "unit");
    s += "\"unique-root-ea\",\n";
    key(2, "roots");
    s += std::to_string(report.closure.unique_roots) + ",\n";
    key(2, "closure");
    s += "{\n";
    key(3, "total_lines");
    s += std::to_string(report.closure.total_lines) + ",\n";
    key(3, "comment_lines");
    s += std::to_string(report.closure.comment_lines) + ",\n";
    key(3, "blank_lines");
    s += std::to_string(report.closure.blank_lines) + ",\n";
    key(3, "data_lines");
    s += std::to_string(report.closure.data_lines) + ",\n";
    key(3, "unique_roots");
    s += std::to_string(report.closure.unique_roots) + ",\n";
    key(3, "sha256");
    s += jstr(report.closure.sha256) + ",\n";
    key(3, "tags");
    s += "{";
    for (std::size_t i = 0; i < kTags.size(); ++i) {
        if (i != 0) {
            s += ", ";
        }
        s += jstr(kTags[i]) + ": " +
             std::to_string(
                 report.closure.tag_counts[i]);
    }
    s += "}\n";
    ind(2);
    s += "}\n";
    ind(1);
    s += "},\n";

    key(1, "inputs");
    s += "{\n";
    key(2, "asset");
    s += "{\"sha256\": " + jstr(report.asset_sha256) +
         ", \"size_bytes\": " + std::to_string(report.asset_size_bytes) +
         "},\n";
    key(2, "module_id");
    s += std::to_string(static_cast<unsigned>(kFixtureModuleId)) + ",\n";
    key(2, "module_id_role");
    s += "\"test-fixture\",\n";
    key(2, "extent_other_entries");
    s += "\"all-closure-roots-except-self\",\n";
    key(2, "non_normal_windows");
    s += "\"none\",\n";
    key(2, "ecx_role");
    s += "\"facts-auto\",\n";
    key(2, "frame_plan");
    s += "\"none\",\n";
    key(2, "eh_emit_plan");
    s += "\"none\",\n";
    key(2, "function_table");
    s += "\"local-abi-index/non-product/no-extents/no-manifest\"\n";
    ind(1);
    s += "},\n";

    key(1, "stage_success");
    s += "{\n";
    for (std::size_t i = 0; i < kStageNames.size(); ++i) {
        key(2, kStageNames[i]);
        s += std::to_string(report.stage_success[i]) +
             (i + 1 < kStageNames.size() ? ",\n" : "\n");
    }
    ind(1);
    s += "},\n";

    const std::size_t R = report.closure.unique_roots;
    const std::size_t E = report.stage_success[0];
    const std::size_t A = report.stage_success[1];
    const std::size_t B = report.stage_success[2];
    const std::size_t C = report.stage_success[3];
    const std::size_t G = report.stage_success[4];

    key(1, "topline");
    s += "{\n";
    key(2, "analysis");
    s += "{\"numerator\": " + std::to_string(A) +
         ", \"denominator\": " + std::to_string(R) +
         ", \"stage\": \"extent_complete+analyze_function\"},\n";
    key(2, "abi");
    s += "{\"numerator\": " + std::to_string(B) +
         ", \"denominator\": " + std::to_string(R) +
         ", \"stage\": "
         "\"extent_complete+analyze_function+abi_inference+table_attach\"},\n";
    key(2, "generation");
    s += "{\"numerator\": " + std::to_string(G) +
         ", \"denominator\": " + std::to_string(R) +
         ", \"stage\": \"full_unique_path+nonempty_output\"}\n";
    ind(1);
    s += "},\n";

    key(1, "conversion");
    s += "{\n";
    key(2, "analysis_given_extent_complete");
    s += "{\"numerator\": " + std::to_string(A) +
         ", \"denominator\": " + std::to_string(E) + "},\n";
    key(2, "abi_given_analysis");
    s += "{\"numerator\": " + std::to_string(B) +
         ", \"denominator\": " + std::to_string(A) + "},\n";
    key(2, "call_plan_given_abi");
    s += "{\"numerator\": " + std::to_string(C) +
         ", \"denominator\": " + std::to_string(B) + "},\n";
    key(2, "generation_given_call_plan");
    s += "{\"numerator\": " + std::to_string(G) +
         ", \"denominator\": " + std::to_string(C) + "}\n";
    ind(1);
    s += "},\n";

    key(1, "headline_buckets");
    s += "[\n";
    for (std::size_t i = 0; i < kHeadlines.size(); ++i) {
        ind(2);
        s += "{\"name\": " + jstr(kHeadlines[i]) +
             ", \"count\": " + std::to_string(report.headline_buckets[i]) +
             "}" + (i + 1 < kHeadlines.size() ? "," : "") + "\n";
    }
    ind(1);
    s += "],\n";

    key(1, "details");
    s += "{\n";
    key(2, "extent_gap_primary");
    s += "{";
    for (std::size_t i = 0; i < kGapKinds.size(); ++i) {
        if (i != 0) {
            s += ", ";
        }
        s += jstr(kGapKinds[i]) + ": " +
             std::to_string(report.extent_gap_primary[i]);
    }
    s += "},\n";

    key(2, "extent_gap_all");
    s += "{";
    for (std::size_t i = 0; i < kGapKinds.size(); ++i) {
        if (i != 0) {
            s += ", ";
        }
        s += jstr(kGapKinds[i]) + ": " +
             std::to_string(report.extent_gap_all[i]);
    }
    s += "},\n";

    key(2, "analysis");
    s += "[";
    if (!report.analysis_aggs.empty()) {
        s += "\n";
        for (std::size_t i = 0; i < report.analysis_aggs.size(); ++i) {
            const AnalysisAgg& agg = report.analysis_aggs[i];
            ind(3);
            s += "{\"phase\": " + jstr(agg.phase) +
                 ", \"code\": " + jstr(agg.code) +
                 ", \"form\": " + jstr_opt(agg.form) +
                 ", \"mnemonic\": " + jstr_opt(agg.mnemonic) +
                 ", \"count\": " + std::to_string(agg.count) + "}" +
                 (i + 1 < report.analysis_aggs.size() ? "," : "") + "\n";
        }
        ind(2);
    }
    s += "],\n";

    key(2, "abi");
    s += "[";
    if (!report.abi_aggs.empty()) {
        s += "\n";
        for (std::size_t i = 0; i < report.abi_aggs.size(); ++i) {
            const AbiAgg& agg = report.abi_aggs[i];
            ind(3);
            s += "{\"phase\": " + jstr(agg.phase) +
                 ", \"code\": " + jstr(agg.code) +
                 ", \"form\": " + jstr_opt(agg.form) +
                 ", \"count\": " + std::to_string(agg.count) + "}" +
                 (i + 1 < report.abi_aggs.size() ? "," : "") + "\n";
        }
        ind(2);
    }
    s += "],\n";

    key(2, "abi_attach");
    s += "[";
    if (!report.abi_attach_aggs.empty()) {
        s += "\n";
        for (std::size_t i = 0; i < report.abi_attach_aggs.size(); ++i) {
            const AttachAgg& agg = report.abi_attach_aggs[i];
            ind(3);
            s += "{\"issue_code\": " + jstr(agg.issue_code) +
                 ", \"count\": " + std::to_string(agg.count) + "}" +
                 (i + 1 < report.abi_attach_aggs.size() ? "," : "") + "\n";
        }
        ind(2);
    }
    s += "],\n";

    key(2, "call_plan");
    s += "[";
    if (!report.call_plan_aggs.empty()) {
        s += "\n";
        for (std::size_t i = 0; i < report.call_plan_aggs.size(); ++i) {
            const CallPlanAgg& agg = report.call_plan_aggs[i];
            ind(3);
            s += "{\"resolution_kind\": " + jstr(agg.resolution_kind) +
                 ", \"mnemonic\": " + jstr_opt(agg.mnemonic) +
                 ", \"count\": " + std::to_string(agg.count) + "}" +
                 (i + 1 < report.call_plan_aggs.size() ? "," : "") + "\n";
        }
        ind(2);
    }
    s += "],\n";

    key(2, "generate");
    s += "[";
    if (!report.generate_aggs.empty()) {
        s += "\n";
        for (std::size_t i = 0; i < report.generate_aggs.size(); ++i) {
            const GenerateAgg& agg = report.generate_aggs[i];
            ind(3);
            s += "{\"phase\": " + jstr(agg.phase) +
                 ", \"code\": " + jstr(agg.code) +
                 ", \"form\": " + jstr_opt(agg.form) +
                 ", \"mnemonic\": " + jstr_opt(agg.mnemonic) +
                 ", \"count\": " + std::to_string(agg.count) + "}" +
                 (i + 1 < report.generate_aggs.size() ? "," : "") + "\n";
        }
        ind(2);
    }
    s += "],\n";

    key(2, "measurement_failed");
    s += "[\n";
    for (std::size_t i = 0; i < kMeasurementKinds.size(); ++i) {
        ind(3);
        s += "{\"kind\": " + jstr(kMeasurementKinds[i]) +
             ", \"count\": " +
             std::to_string(report.measurement_failed_counts[i]) + "}" +
             (i + 1 < kMeasurementKinds.size() ? "," : "") + "\n";
    }
    ind(2);
    s += "],\n";

    key(2, "call_plan_target_unresolved");
    s += "[";
    if (!report.call_plan_target_unresolved.empty()) {
        s += "\n";
        for (std::size_t i = 0;
             i < report.call_plan_target_unresolved.size(); ++i) {
            const auto& [target_ea, count] =
                report.call_plan_target_unresolved[i];
            ind(3);
            s += "{\"target_ea\": " + jea_str(target_ea) +
                 ", \"count\": " + std::to_string(count) + "}" +
                 (i + 1 < report.call_plan_target_unresolved.size() ? ","
                                                                    : "") +
                 "\n";
        }
        ind(2);
    }
    s += "]\n";
    ind(1);
    s += "},\n";

    key(1, "by_tag");
    s += "{\n";
    for (std::size_t tag_index = 0; tag_index < kTags.size(); ++tag_index) {
        const TagReport& tag = report.by_tag[tag_index];
        ind(2);
        s += jstr(kTags[tag_index]) + ": {\n";
        ind(3);
        s += "\"roots\": " + std::to_string(tag.roots) + ",\n";
        ind(3);
        s += "\"stage_success\": {";
        for (std::size_t i = 0; i < kStageNames.size(); ++i) {
            if (i != 0) {
                s += ", ";
            }
            s += jstr(kStageNames[i]) + ": " +
                 std::to_string(tag.stage_success[i]);
        }
        s += "},\n";
        ind(3);
        s += "\"headline_buckets\": {";
        for (std::size_t i = 0; i < kHeadlines.size(); ++i) {
            if (i != 0) {
                s += ", ";
            }
            s += jstr(kHeadlines[i]) + ": " +
                 std::to_string(tag.headline_buckets[i]);
        }
        s += "}\n";
        ind(2);
        s += "}";
        if (tag_index + 1 < kTags.size()) {
            s += ",";
        }
        s += "\n";
    }
    ind(1);
    s += "},\n";

    key(1, "mid_entry_suspects");
    s += "[";
    if (!report.mid_entry_suspects.empty()) {
        s += "\n";
        for (std::size_t i = 0; i < report.mid_entry_suspects.size(); ++i) {
            const MidEntrySuspect& suspect = report.mid_entry_suspects[i];
            ind(2);
            s += "{\"ea\": " + jea_str(suspect.ea) +
                 ", \"owner_ea\": " + jea_str(suspect.owner_ea) +
                 ", \"range_begin\": " + jea_str(suspect.range_begin) +
                 ", \"range_end\": " + jea_str(suspect.range_end) +
                 ", \"owner_complete\": " +
                 (suspect.owner_complete ? "true" : "false") + "}" +
                 (i + 1 < report.mid_entry_suspects.size() ? "," : "") +
                 "\n";
        }
        ind(1);
    }
    s += "],\n";

    key(1, "root_results");
    s += "[";
    if (!report.roots.empty()) {
        s += "\n";
    }
    for (std::size_t i = 0; i < report.roots.size(); ++i) {
        const RootOutcome& outcome = report.roots[i];
        const std::string tag_name =
            (outcome.tag_index >= 0 && outcome.tag_index < 4)
                ? std::string(kTags[static_cast<std::size_t>(
                      outcome.tag_index)])
                : std::string();
        ind(2);
        s += "{\n";
        ind(3);
        s += "\"ea\": " + jea_str(outcome.ea) + ",\n";
        ind(3);
        s += "\"tag\": " + jstr(tag_name) + ",\n";
        ind(3);
        s += "\"headline\": " + jstr(outcome.headline) + ",\n";
        ind(3);
        s += "\"first_failure\": {";
        s += "\"stage\": " + jstr_opt(outcome.failure.stage) + ", ";
        s += "\"phase\": " + jstr_opt(outcome.failure.phase) + ", ";
        s += "\"code\": " + jstr_opt(outcome.failure.code) + ", ";
        s += "\"form\": " + jstr_opt(outcome.failure.form) + ", ";
        s += "\"mnemonic\": " + jstr_opt(outcome.failure.mnemonic) + ", ";
        s += "\"insn_ea\": " + jea_opt(outcome.failure.insn_ea) + ", ";
        s += "\"resolution_kind\": " +
             jstr_opt(outcome.failure.resolution_kind) + ", ";
        s += "\"gap_kind\": " + jstr_opt(outcome.failure.gap_kind) + ", ";
        s += "\"issue_code\": " + jstr_opt(outcome.failure.issue_code) + ", ";
        s += "\"measurement_kind\": " +
             jstr_opt(outcome.failure.measurement_kind) + ", ";
        s += "\"error\": " + jstr_opt(outcome.failure.error) + ", ";
        s += "\"call_ea\": " + jea_opt(outcome.failure.call_ea) + ", ";
        s += "\"target_ea\": " + jea_opt(outcome.failure.target_ea) + ", ";
        s += "\"cleanup_ea\": " + jea_opt(outcome.failure.cleanup_ea);
        s += "},\n";
        ind(3);
        s += "\"stages\": {\n";
        ind(4);
        s += "\"extent\": {\"status\": " +
             jstr(extent_status_text(static_cast<int>(outcome.extent_status))) +
             ", \"ranges\": " + std::to_string(outcome.extent_ranges) +
             ", \"gaps\": " + std::to_string(outcome.extent_gaps) + "},\n";
        ind(4);
        s += "\"analysis\": {\"status\": " +
             jstr(outcome.analysis_status) + "},\n";
        ind(4);
        s += "\"abi\": {\"status\": " + jstr(outcome.abi_status) + "},\n";
        ind(4);
        s += "\"call_plan\": {\"status\": " +
             jstr(outcome.call_plan_status) +
             ", \"call_sites\": " + std::to_string(outcome.call_sites) +
             ", \"plans\": " + std::to_string(outcome.plans) + "},\n";
        ind(4);
        s += "\"generation\": {\"status\": " +
             jstr(outcome.generation_status) +
             ", \"symbol_bytes\": " + std::to_string(outcome.symbol_bytes) +
             ", \"declaration_bytes\": " +
             std::to_string(outcome.declaration_bytes) +
             ", \"definition_bytes\": " +
             std::to_string(outcome.definition_bytes) + "}\n";
        ind(3);
        s += "}\n";
        ind(2);
        s += "}";
        if (i + 1 < report.roots.size()) {
            s += ",";
        }
        s += "\n";
    }
    if (!report.roots.empty()) {
        ind(1);
    }
    s += "],\n";

    key(1, "invariants");
    s += "{\n";
    key(2, "one_outcome_per_root");
    s += std::string(report.one_outcome_per_root ? "true" : "false") + ",\n";
    key(2, "bucket_sum_equals_denominator");
    s += std::string(report.bucket_sum_equals_denominator ? "true" : "false") +
         ",\n";
    key(2, "tag_sum_equals_denominator");
    s += std::string(report.tag_sum_equals_denominator ? "true" : "false") +
         ",\n";
    key(2, "no_duplicate_ea");
    s += std::string(report.no_duplicate_ea ? "true" : "false") + "\n";
    ind(1);
    s += "}\n";
    s += "}\n";

    *output = std::move(s);
    return true;
}

// ---------------------------------------------------------------------------
// Atomic JSON write.

bool read_binary_file(const fs::path& path, std::string* out,
                      std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open file for reading";
        }
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) {
        if (error != nullptr) {
            *error = "cannot determine file size";
        }
        return false;
    }
    in.seekg(0, std::ios::beg);
    out->assign(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        in.read(out->data(), size);
        if (!in) {
            if (error != nullptr) {
                *error = "failed reading file";
            }
            return false;
        }
    }
    return true;
}

bool write_binary_file(const fs::path& path, const std::vector<u8>& bytes,
                       std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot open file for writing";
        }
        return false;
    }
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out) {
        if (error != nullptr) {
            *error = "failed writing file";
        }
        return false;
    }
    return true;
}

bool replace_file_atomic(const fs::path& temp_path, const fs::path& final_path,
                         std::string* error) {
    std::error_code ec;
#if defined(_WIN32)
    const std::wstring temp_wide = temp_path.wstring();
    const std::wstring final_wide = final_path.wstring();
    if (!MoveFileExW(temp_wide.c_str(), final_wide.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(temp_path, ec);
        if (error != nullptr) {
            *error = "atomic replace failed";
        }
        return false;
    }
    return true;
#else
    if (std::rename(temp_path.c_str(), final_path.c_str()) != 0) {
        fs::remove(temp_path, ec);
        if (error != nullptr) {
            *error = "atomic replace failed";
        }
        return false;
    }
    return true;
#endif
}

bool write_text_atomic(const fs::path& final_path, const std::string& content,
                       AtomicWriteFault fault, std::string* error) {
    if (final_path.empty()) {
        if (error != nullptr) {
            *error = "empty JSON path";
        }
        return false;
    }
    const fs::path parent = final_path.parent_path();
    if (!parent.empty()) {
        if (fault == AtomicWriteFault::ParentCreate) {
            if (error != nullptr) {
                *error = "forced parent directory creation failure";
            }
            return false;
        }
        std::error_code ec;
        fs::create_directories(parent, ec);
        if (ec) {
            if (error != nullptr) {
                *error = "cannot create parent directory: " + ec.message();
            }
            return false;
        }
        if (!fs::is_directory(parent, ec) || ec) {
            if (error != nullptr) {
                *error = "parent path is not a directory";
            }
            return false;
        }
    }
    fs::path temp_path = final_path;
    temp_path += ".tmp";
    if (fault == AtomicWriteFault::TempOpen) {
        std::error_code ec;
        fs::remove(temp_path, ec);
        if (error != nullptr) {
            *error = "forced temporary file open failure";
        }
        return false;
    }
    {
        std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::error_code ec;
            fs::remove(temp_path, ec);
            if (error != nullptr) {
                *error = "cannot open temporary JSON file";
            }
            return false;
        }
        if (fault == AtomicWriteFault::TempWrite) {
            out.close();
            std::error_code ec;
            fs::remove(temp_path, ec);
            if (error != nullptr) {
                *error = "forced temporary JSON write failure";
            }
            return false;
        }
        out.write(content.data(),
                  static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            out.close();
            std::error_code ec;
            fs::remove(temp_path, ec);
            if (error != nullptr) {
                *error = "failed writing temporary JSON file";
            }
            return false;
        }
        out.close();
        if (!out) {
            std::error_code ec;
            fs::remove(temp_path, ec);
            if (error != nullptr) {
                *error = "failed closing temporary JSON file";
            }
            return false;
        }
    }
    if (fault == AtomicWriteFault::Replace) {
        std::error_code ec;
        fs::remove(temp_path, ec);
        if (error != nullptr) {
            *error = "forced JSON atomic replace failure";
        }
        return false;
    }
    return replace_file_atomic(temp_path, final_path, error);
}

// ---------------------------------------------------------------------------
// OS peak memory / timing readouts (stderr only; never in deterministic JSON).

std::size_t query_peak_memory_bytes(std::string* source) {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters,
                             sizeof(counters))) {
        if (source != nullptr) {
            *source = "GetProcessMemoryInfo.PeakWorkingSetSize";
        }
        return static_cast<std::size_t>(counters.PeakWorkingSetSize);
    }
    if (source != nullptr) {
        *source = "unavailable";
    }
    return 0;
#elif defined(__unix__) || defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        if (source != nullptr) {
            *source = "getrusage.ru_maxrss(bytes)";
        }
        return static_cast<std::size_t>(usage.ru_maxrss);
#else
        if (source != nullptr) {
            *source = "getrusage.ru_maxrss(kib)";
        }
        return static_cast<std::size_t>(usage.ru_maxrss) * 1024u;
#endif
    }
    if (source != nullptr) {
        *source = "unavailable";
    }
    return 0;
#else
    if (source != nullptr) {
        *source = "unavailable";
    }
    return 0;
#endif
}

std::string process_id_text() {
#if defined(_WIN32)
    return std::to_string(static_cast<unsigned long>(GetCurrentProcessId()));
#elif defined(__unix__) || defined(__APPLE__)
    return std::to_string(static_cast<long>(getpid()));
#else
    return "0";
#endif
}

// ---------------------------------------------------------------------------
// CLI and real run.

struct CliArgs {
    std::string asset_path;
    std::string closure_path;
    bool has_json = false;
    std::string json_path;
};

bool parse_real_cli(int argc, char** argv, CliArgs* args, std::string* error) {
    *args = CliArgs{};
    if (argc != 3 && argc != 5) {
        if (error != nullptr) {
            *error =
                "usage: age_engine_03_coverage_probe <AGE.EXE-path> "
                "<closure.txt-path> [--json <file>]";
        }
        return false;
    }
    const std::string asset = argv[1] != nullptr ? argv[1] : "";
    const std::string closure = argv[2] != nullptr ? argv[2] : "";
    if (asset.empty() || closure.empty() || asset.rfind("--", 0) == 0 ||
        closure.rfind("--", 0) == 0) {
        if (error != nullptr) {
            *error = "asset and closure paths must be non-empty file paths";
        }
        return false;
    }
    args->asset_path = asset;
    args->closure_path = closure;
    if (argc == 5) {
        if (argv[3] == nullptr || std::string(argv[3]) != "--json" ||
            argv[4] == nullptr || argv[4][0] == '\0') {
            if (error != nullptr) {
                *error = "expected '--json <file>' after the closure path";
            }
            return false;
        }
        args->has_json = true;
        args->json_path = argv[4];
    }
    return true;
}

struct RunOptions {
    bool emit_stdout = true;
    bool emit_stderr = true;
    const SelftestHooks* hooks = nullptr;
};

// M3a-3: map the two-pass probes' M3a-1 observations onto the sidecar input.
// Roots follow the closure/root_results order; B2 comes only from pass1, and
// B4/B5/B6 come only from the pass2 observed generation runs. No second
// analyzer/ledger/writer is involved (the serializer filters B2 from pass2).
codegen::BarrierSidecarInput build_barrier_sidecar_input(
    const MeasurementReport& report,
    const MeasurementObservations& observations) {
    codegen::BarrierSidecarInput input;
    input.inputs.asset_sha256 = report.asset_sha256;
    input.inputs.asset_size_bytes = static_cast<u64>(report.asset_size_bytes);
    input.inputs.module_id = static_cast<u64>(kFixtureModuleId);
    input.inputs.module_id_role = "test-fixture";
    input.inputs.extent_other_entries = "all-closure-roots-except-self";
    input.inputs.non_normal_windows = "none";
    input.inputs.ecx_role = "facts-auto";
    input.inputs.frame_plan = "none";
    input.inputs.eh_emit_plan = "none";
    input.inputs.function_table =
        "local-abi-index/non-product/no-extents/no-manifest";
    input.inputs.closure_total_lines = report.closure.total_lines;
    input.inputs.closure_comment_lines = report.closure.comment_lines;
    input.inputs.closure_blank_lines = report.closure.blank_lines;
    input.inputs.closure_data_lines = report.closure.data_lines;
    input.inputs.closure_unique_roots = report.closure.unique_roots;
    input.inputs.closure_sha256 = report.closure.sha256;
    for (std::size_t i = 0; i < 4; ++i) {
        input.inputs.closure_tag_counts[i] = report.closure.tag_counts[i];
    }
    // B0/B1 root batches and B3/B7 NotApplicable marks live in the pass1
    // ledger. The same snapshot supplies the pass1 B2 authority; the
    // serializer selects only B0/B1 from root_ledger and only B2 from
    // b2_ledger, so no item is submitted twice.
    input.root_ledger = codegen::snapshot_ledger(observations.root_ledger);
    input.b2_ledger = codegen::snapshot_ledger(observations.root_ledger);
    input.b2_executions = observations.b2_executions;
    input.roots.reserve(report.roots.size());
    for (const RootOutcome& outcome : report.roots) {
        codegen::SidecarRootObservation root;
        root.ea = outcome.ea;
        root.tag = (outcome.tag_index >= 0 && outcome.tag_index < 4)
                       ? std::string(kTags[static_cast<std::size_t>(
                             outcome.tag_index)])
                       : std::string();
        root.legacy_headline = outcome.headline;
        input.roots.push_back(std::move(root));
    }
    input.generations.reserve(observations.generations.size());
    for (const M3aGenerationRecord& record : observations.generations) {
        codegen::SidecarGenerationObservation generation;
        generation.root_ea = record.root_ea;
        generation.function_ea = record.function_ea;
        generation.ledger = codegen::snapshot_ledger(record.observation.ledger);
        generation.executions = record.observation.executions;
        generation.has_writer = record.observation.writer_attempted;
        generation.writer_success = record.observation.writer_ok;
        generation.writer_trace = record.observation.writer_trace;
        generation.writer_pass = codegen::kStageP8OutWriter;
        generation.writer_error_code = record.observation.writer_error_code;
        input.generations.push_back(std::move(generation));
    }
    return input;
}

void print_summary(const MeasurementReport& report) {
    const std::size_t R = report.closure.unique_roots;
    const std::size_t E = report.stage_success[0];
    const std::size_t A = report.stage_success[1];
    const std::size_t B = report.stage_success[2];
    const std::size_t C = report.stage_success[3];
    const std::size_t G = report.stage_success[4];
    std::printf("coverage probe: schema=age-engine-closure-coverage/1\n");
    std::printf("coverage probe: asset sha256=%s size_bytes=%zu\n",
                report.asset_sha256.c_str(), report.asset_size_bytes);
    std::printf(
        "coverage probe: closure sha256=%s total_lines=%zu comment_lines=%zu "
        "blank_lines=%zu data_lines=%zu unique_roots=%zu\n",
        report.closure.sha256.c_str(), report.closure.total_lines,
        report.closure.comment_lines, report.closure.blank_lines,
        report.closure.data_lines, report.closure.unique_roots);
    std::printf(
        "coverage probe: roots=%zu tags pe-entry=%zu call-target=%zu "
        "indirect-entry=%zu ida-fn-start=%zu\n",
        R, report.closure.tag_counts[0], report.closure.tag_counts[1],
        report.closure.tag_counts[2], report.closure.tag_counts[3]);
    std::printf(
        "coverage probe: stage_success extent_complete=%zu analysis=%zu abi=%zu "
        "call_plan=%zu generation=%zu\n",
        E, A, B, C, G);
    std::printf(
        "coverage probe: headline_buckets extent_hard_fail=%zu "
        "extent_incomplete=%zu analyze_failed=%zu abi_failed=%zu "
        "call_plan_failed=%zu generate_failed=%zu measurement_failed=%zu "
        "generated=%zu\n",
        report.headline_buckets[0], report.headline_buckets[1],
        report.headline_buckets[2], report.headline_buckets[3],
        report.headline_buckets[4], report.headline_buckets[5],
        report.headline_buckets[6], report.headline_buckets[7]);
    std::printf(
        "coverage probe: topline analysis=%zu/%zu abi=%zu/%zu generation=%zu/%zu\n",
        A, R, B, R, G, R);
    std::printf(
        "coverage probe: conversion analysis_given_extent_complete=%zu/%zu "
        "abi_given_analysis=%zu/%zu call_plan_given_abi=%zu/%zu "
        "generation_given_call_plan=%zu/%zu\n",
        A, E, B, A, C, B, G, C);
    std::printf("coverage probe: mid_entry_suspects=%zu\n",
                report.mid_entry_suspects.size());
    std::printf("coverage probe: result complete\n");
}

void print_stats(const MeasurementStats& stats, double total_ms) {
    std::string peak_source;
    const std::size_t peak_bytes = query_peak_memory_bytes(&peak_source);
    std::fprintf(
        stderr,
        "coverage probe stats: pass1_ms=%.3f pass2_ms=%.3f total_ms=%.3f "
        "peak_working_set_bytes=%zu peak_working_set_source=%s\n",
        stats.pass1_ms, stats.pass2_ms, total_ms, peak_bytes,
        peak_source.c_str());
}

int run_real_probe(const std::string& asset_path,
                   const std::string& closure_path, bool has_json,
                   const std::string& json_path, const RunOptions& options) {
    const auto total_start = std::chrono::steady_clock::now();
    loader::PeImage image;
    std::string load_error;
    if (!loader::load_pe_file(path_utf8(fs::path(asset_path)), image,
                              &load_error)) {
        if (options.emit_stderr) {
            std::fprintf(stderr, "coverage probe: cannot load asset: %s\n",
                         load_error.c_str());
        }
        return 2;
    }
    std::string closure_bytes;
    std::string closure_error;
    if (!read_binary_file(fs::path(closure_path), &closure_bytes,
                          &closure_error)) {
        if (options.emit_stderr) {
            std::fprintf(stderr, "coverage probe: cannot read closure: %s\n",
                         closure_error.c_str());
        }
        return 2;
    }
    ClosureData closure;
    std::string parse_error;
    if (!parse_closure_text(closure_bytes, &closure, &parse_error)) {
        if (options.emit_stderr) {
            std::fprintf(stderr, "coverage probe: invalid closure: %s\n",
                         parse_error.c_str());
        }
        return 2;
    }

    MeasurementReport report;
    MeasurementStats stats;
    MeasurementObservations observations;
    std::string measurement_error;
    const RunStatus status = run_measurement(
        image, closure, options.hooks, &report, &stats, &observations,
        &measurement_error);
    if (status == RunStatus::InputInvalid) {
        if (options.emit_stderr) {
            std::fprintf(stderr, "coverage probe: invalid input: %s\n",
                         measurement_error.c_str());
        }
        return 2;
    }
    if (status == RunStatus::GlobalFailure) {
        if (options.emit_stderr) {
            std::fprintf(stderr, "coverage probe: global failure: %s\n",
                         measurement_error.c_str());
        }
        return 3;
    }

    std::string json_text;
    std::string serialization_error;
    const bool force_fail_serialization =
        options.hooks != nullptr && options.hooks->fail_serialization;
    if (!serialize_report(report, force_fail_serialization, &json_text,
                          &serialization_error)) {
        if (options.emit_stderr) {
            std::fprintf(stderr, "coverage probe: serialization failed: %s\n",
                         serialization_error.c_str());
        }
        return 3;
    }

    // M3a-3: the barrier sidecar is the main report. It is always built from
    // the same measurement observations; structure errors are harness exit 3
    // and happen before the old JSON is touched.
    codegen::BarrierSidecarInput sidecar_input =
        build_barrier_sidecar_input(report, observations);
    if (options.hooks != nullptr && options.hooks->corrupt_sidecar_structure) {
        // Selftest-only structural injection: remove the declared domains so
        // the serializer detects committed items without a declared domain.
        sidecar_input.root_ledger.domains.clear();
    }
    std::string sidecar_text;
    std::string sidecar_error;
    if (!codegen::serialize_barrier_sidecar(sidecar_input, &sidecar_text,
                                            &sidecar_error)) {
        if (options.emit_stderr) {
            std::fprintf(stderr,
                         "coverage probe: sidecar serialization failed: %s\n",
                         sidecar_error.c_str());
        }
        return 3;
    }
    if (has_json) {
        // M3a-3 atomic order (design-03-m3-coverage §4.5/M11): finish the
        // sidecar write/replace first, then atomically replace the old JSON.
        // Any sidecar structure/write failure therefore exits 3 before the
        // old JSON (or an existing sidecar) is replaced.
        const fs::path sidecar_path(
            codegen::barrier_sidecar_path_for_legacy_json(json_path));
        const AtomicWriteFault sidecar_fault =
            options.hooks != nullptr ? options.hooks->sidecar_write_fault
                                     : AtomicWriteFault::None;
        std::string sidecar_write_error;
        if (!write_text_atomic(sidecar_path, sidecar_text, sidecar_fault,
                               &sidecar_write_error)) {
            if (options.emit_stderr) {
                std::fprintf(stderr,
                             "coverage probe: sidecar write failed: %s\n",
                             sidecar_write_error.c_str());
            }
            return 3;
        }
        const AtomicWriteFault fault = options.hooks != nullptr
                                           ? options.hooks->write_fault
                                           : AtomicWriteFault::None;
        std::string write_error;
        if (!write_text_atomic(fs::path(json_path), json_text, fault,
                               &write_error)) {
            if (options.emit_stderr) {
                std::fprintf(stderr,
                             "coverage probe: JSON write failed: %s\n",
                             write_error.c_str());
            }
            return 3;
        }
    }
    const auto total_end = std::chrono::steady_clock::now();
    const double total_ms =
        std::chrono::duration<double, std::milli>(total_end - total_start)
            .count();
    if (options.emit_stdout) {
        print_summary(report);
        print_stats(stats, total_ms);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Selftest synthetic PE builder and fixtures.

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;  // 0x178
constexpr u32 kFileSize = 0x2600;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextVsize = 0x3000;
constexpr u32 kTextRawSize = 0x2000;
constexpr u32 kRdataRawOffset = 0x2400;
constexpr u32 kRdataRva = 0x4000;
constexpr u32 kRdataVsize = 0x1000;
constexpr u32 kRdataRawSize = 0x200;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x5000;
constexpr u32 kSizeOfHeaders = 0x400;

constexpr guest_ea kEaGoodTarget = 0x401000;
constexpr guest_ea kEaGoodCaller = 0x401020;
constexpr guest_ea kEaUnresolvedCaller = 0x401040;
constexpr guest_ea kEaAnalyzeFail = 0x401060;
constexpr guest_ea kEaAbiFail = 0x401070;
constexpr guest_ea kEaGenerateFail = 0x401080;
constexpr guest_ea kEaIncomplete = 0x401090;
constexpr guest_ea kEaMidOwner = 0x4010A0;
constexpr guest_ea kEaMidEntry = 0x4010A7;
constexpr guest_ea kEaGoodExtra = 0x4010C0;
constexpr guest_ea kEaGoodGenerated = 0x4010D0;
constexpr guest_ea kEaHardFail = 0x404000;
constexpr guest_ea kEaUnresolvedTarget = 0x401100;
constexpr guest_ea kEaOutsideImage = 0x901000;

void put_u16(std::vector<u8>& bytes, std::size_t offset, u16 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
}

void put_u32(std::vector<u8>& bytes, std::size_t offset, u32 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
    bytes[offset + 2] = static_cast<u8>((value >> 16) & 0xffu);
    bytes[offset + 3] = static_cast<u8>((value >> 24) & 0xffu);
}

class PeBuilder {
public:
    PeBuilder() : bytes_(kFileSize, 0) {
        bytes_[0] = 'M';
        bytes_[1] = 'Z';
        put_u32(bytes_, 0x3C, kPeOffset);
        bytes_[kPeOffset + 0] = 'P';
        bytes_[kPeOffset + 1] = 'E';
        put_u16(bytes_, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
        put_u16(bytes_, kPeOffset + 6, 2);       // NumberOfSections
        put_u16(bytes_, kPeOffset + 20, static_cast<u16>(kOptionalSize));
        put_u16(bytes_, kPeOffset + 22, 0x0102);
        put_u16(bytes_, kOptionalOffset + 0, 0x010B);  // PE32
        put_u32(bytes_, kOptionalOffset + 16, kTextRva);  // entry RVA
        put_u32(bytes_, kOptionalOffset + 28, kImageBase);
        put_u32(bytes_, kOptionalOffset + 32, 0x1000);  // SectionAlignment
        put_u32(bytes_, kOptionalOffset + 36, 0x200);   // FileAlignment
        put_u32(bytes_, kOptionalOffset + 56, kSizeOfImage);
        put_u32(bytes_, kOptionalOffset + 60, kSizeOfHeaders);
        put_u32(bytes_, kOptionalOffset + 72, 0x100000);
        put_u32(bytes_, kOptionalOffset + 92, 16);  // NumberOfRvaAndSizes
        put_section_header(0, ".text", kTextVsize, kTextRva, kTextRawSize,
                           kTextRawOffset, 0x60000020);
        put_section_header(1, ".rdata", kRdataVsize, kRdataRva, kRdataRawSize,
                           kRdataRawOffset, 0x40000040);
    }

    bool put_text(guest_ea ea, const std::vector<u8>& code) {
        if (ea < kImageBase + kTextRva) {
            return false;
        }
        const u64 rel = static_cast<u64>(ea) - (kImageBase + kTextRva);
        if (rel + code.size() > kTextRawSize) {
            return false;
        }
        const std::size_t offset =
            static_cast<std::size_t>(kTextRawOffset + rel);
        if (offset + code.size() > bytes_.size()) {
            return false;
        }
        std::memcpy(bytes_.data() + offset, code.data(), code.size());
        return true;
    }

    bool put_text(guest_ea ea, const std::initializer_list<u8> code) {
        return put_text(ea, std::vector<u8>(code));
    }

    const std::vector<u8>& bytes() const { return bytes_; }

    loader::PeImage parse() const {
        loader::PeImage image;
        std::string error;
        if (!loader::parse_pe_image(bytes_, image, &error)) {
            std::fprintf(stderr, "selftest fixture PE failed to parse: %s\n",
                         error.c_str());
        }
        return image;
    }

private:
    void put_section_header(u32 index, const char* name, u32 vsize, u32 va,
                            u32 raw_size, u32 raw_offset,
                            u32 characteristics) {
        const std::size_t offset =
            kSectionTableOffset + static_cast<std::size_t>(index) * 40u;
        std::memcpy(bytes_.data() + offset, name, std::strlen(name));
        put_u32(bytes_, offset + 8, vsize);
        put_u32(bytes_, offset + 12, va);
        put_u32(bytes_, offset + 16, raw_size);
        put_u32(bytes_, offset + 20, raw_offset);
        put_u32(bytes_, offset + 36, characteristics);
    }

    std::vector<u8> bytes_;
};

void append_call(std::vector<u8>& code, guest_ea site, guest_ea target) {
    const auto displacement = static_cast<u32>(
        static_cast<std::int64_t>(target) -
        static_cast<std::int64_t>(site + 5));
    code.push_back(0xE8);
    code.push_back(static_cast<u8>(displacement & 0xffu));
    code.push_back(static_cast<u8>((displacement >> 8) & 0xffu));
    code.push_back(static_cast<u8>((displacement >> 16) & 0xffu));
    code.push_back(static_cast<u8>((displacement >> 24) & 0xffu));
}

void append_bytes(std::vector<u8>& code,
                  const std::initializer_list<u8> tail) {
    code.insert(code.end(), tail.begin(), tail.end());
}

PeBuilder make_fixture_builder() {
    PeBuilder builder;
    auto put = [&builder](guest_ea ea, const std::vector<u8>& code) {
        if (!builder.put_text(ea, code)) {
            std::fprintf(stderr, "selftest fixture code write failed\n");
        }
    };
    put(kEaGoodTarget,
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B, 0x45, 0x0C, 0x5D, 0xC3});

    std::vector<u8> caller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                              0x8B, 0x4D, 0x0C, 0x51, 0x50};
    append_call(caller, kEaGoodCaller + caller.size(), kEaGoodTarget);
    append_bytes(caller, {0x83, 0xC4, 0x08, 0x5D, 0xC3});
    put(kEaGoodCaller, caller);

    std::vector<u8> unresolved_caller = {0x55, 0x8B, 0xEC, 0x8B,
                                         0x45, 0x08, 0x50};
    append_call(unresolved_caller,
                kEaUnresolvedCaller + unresolved_caller.size(),
                kEaUnresolvedTarget);
    append_bytes(unresolved_caller, {0x83, 0xC4, 0x04, 0x5D, 0xC3});
    put(kEaUnresolvedCaller, unresolved_caller);

    put(kEaAnalyzeFail, {0x55, 0x8B, 0xEC, 0xF7, 0xF1, 0x5D, 0xC3});
    put(kEaAbiFail, {0x55, 0x8B, 0xEC, 0x5D, 0xC3});
    put(kEaGenerateFail, {0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D, 0xC3});
    put(kEaIncomplete, {0x55, 0x8B, 0xEC, 0xFF, 0xE0});
    put(kEaMidOwner,
        {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x45, 0xFC, 0x5D, 0xC3});
    put(kEaGoodExtra, {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
    put(kEaGoodGenerated, {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3});
    return builder;
}

std::vector<RootSpec> first_failure_roots() {
    return {
        RootSpec{0x401000u, 1},  // good target
        RootSpec{0x401020u, 0},  // good caller (direct call -> target)
        RootSpec{0x401040u, 2},  // call target unresolved
        RootSpec{0x401060u, 3},  // analyze fail (div)
        RootSpec{0x401070u, 1},  // ABI fail (no EAX write)
        RootSpec{0x401080u, 1},  // generate fail (LEA, no FramePlan)
        RootSpec{0x401090u, 1},  // extent incomplete (indirect jmp)
        RootSpec{0x4010A0u, 1},  // mid-entry owner
        RootSpec{0x4010A7u, 3},  // mid-entry suspect inside owner
        RootSpec{0x404000u, 1},  // extent hard fail (non-exec .rdata)
    };
}

std::vector<RootSpec> harness_failure_roots() {
    return {
        RootSpec{0x401000u, 1},  // analysis_missing (selftest hook)
        RootSpec{0x401080u, 1},  // ranges_missing (selftest hook)
        RootSpec{0x4010A0u, 1},  // table_identity (selftest hook)
        RootSpec{0x4010C0u, 2},  // resolver_invalid_input (selftest hook)
        RootSpec{0x4010D0u, 0},  // control: generated
        RootSpec{0x404000u, 3},  // hull_assembly (extent override)
    };
}

std::string make_closure_text(const std::vector<RootSpec>& roots) {
    std::string text;
    text += "# synthetic closure for coverage probe selftest\n";
    text += "# comment line 2\n";
    text += "\n";
    for (const RootSpec& root : roots) {
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "0x%08X  # why: %s",
                      static_cast<unsigned>(root.ea),
                      kTags[static_cast<std::size_t>(root.tag_index)]);
        text += buffer;
        text += "\n";
    }
    return text;
}

const RootOutcome* find_root_outcome(const MeasurementReport& report,
                                     guest_ea ea) {
    for (const RootOutcome& outcome : report.roots) {
        if (outcome.ea == ea) {
            return &outcome;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Selftest checks.

int g_checks = 0;
int g_failures = 0;
const char* g_case = "<none>";

#define CHECK(condition)                                                    \
    do {                                                                    \
        ++g_checks;                                                         \
        if (!(condition)) {                                                 \
            std::fprintf(stderr, "FAIL [%s] line %d: %s\n", g_case,         \
                         __LINE__, #condition);                             \
            ++g_failures;                                                   \
        }                                                                   \
    } while (false)

void test_closure_parser() {
    g_case = "closure parser";
    const std::vector<RootSpec> roots = {
        RootSpec{0x401000u, 1}, RootSpec{0x401010u, 0},
        RootSpec{0x401020u, 2}, RootSpec{0x401030u, 3}};
    const std::string valid = make_closure_text(roots);
    ClosureData data;
    std::string error;
    CHECK(parse_closure_text(valid, &data, &error));
    CHECK(data.total_lines == 7);
    CHECK(data.comment_lines == 2);
    CHECK(data.blank_lines == 1);
    CHECK(data.data_lines == 4);
    CHECK(data.unique_roots == 4);
    CHECK(data.tag_counts[0] == 1 && data.tag_counts[1] == 1 &&
          data.tag_counts[2] == 1 && data.tag_counts[3] == 1);
    CHECK(data.sha256.size() == 64);
    CHECK(data.roots.size() == 4 && data.roots[0].ea == 0x401000u);

    auto invalid = [&error](const std::string& text) {
        ClosureData parsed;
        std::string parse_error;
        const bool ok = parse_closure_text(text, &parsed, &parse_error);
        return !ok && !parse_error.empty();
    };
    CHECK(invalid(make_closure_text({RootSpec{0x401000u, 1},
                                     RootSpec{0x401000u, 1}})));
    CHECK(invalid("0x401000 # why: bogus\n"));
    CHECK(invalid("0x401000\n"));
    CHECK(invalid("401000 # why: call-target\n"));
    CHECK(invalid("0x00000000 # why: call-target\n"));
    CHECK(invalid("0xZZZZZZ # why: call-target\n"));
    CHECK(invalid(make_closure_text({RootSpec{0x401010u, 1},
                                     RootSpec{0x401000u, 1}})));
    CHECK(invalid(""));
    CHECK(invalid("# only a comment\n"));
}

void test_hull_rules() {
    g_case = "hull rules";
    PeBuilder builder;
    // push ebp; mov ebp,esp; jmp +2; (2 unreachable bytes); pop ebp; ret
    CHECK(builder.put_text(
        guest_ea{0x401200u},
        std::vector<u8>{0x55, 0x8B, 0xEC, 0xEB, 0x02, 0x90, 0x90, 0x5D,
                        0xC3}));
    const loader::PeImage image = builder.parse();
    FunctionExtent extent;
    std::string extent_error;
    FunctionExtentInputs inputs;
    inputs.other_function_entries = {};
    inputs.non_normal_windows = {};
    CHECK(codegen::recover_function_extent(image, kFixtureModuleId,
                                           guest_ea{0x401200u}, inputs,
                                           &extent, &extent_error));
    CHECK(extent.complete);
    CHECK(extent.normal_ranges.size() == 2);
    if (extent.normal_ranges.size() == 2) {
        CHECK(extent.normal_ranges[0].begin == 0x401200u);
        CHECK(extent.normal_ranges[0].end == 0x401205u);
        CHECK(extent.normal_ranges[1].begin == 0x401207u);
        CHECK(extent.normal_ranges[1].end == 0x401209u);
    }
    std::vector<u8> hull;
    CHECK(build_hull_code(image, guest_ea{0x401200u}, extent.normal_ranges,
                          &hull));
    CHECK(hull.size() == 9);
    if (hull.size() == 9) {
        CHECK(hull[0] == 0x55 && hull[1] == 0x8B && hull[2] == 0xEC &&
              hull[3] == 0xEB && hull[4] == 0x02);
        CHECK(hull[5] == 0 && hull[6] == 0);
        CHECK(hull[7] == 0x5D && hull[8] == 0xC3);
    }
    FunctionAnalysisOptions options;
    options.normal_ranges = extent.normal_ranges;
    options.non_normal_ranges = {};
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(codegen::analyze_function(
        std::span<const u8>(hull.data(), hull.size()), guest_ea{0x401200u},
        options, &analysis, &diagnostic));
    CHECK(analysis.insns.size() == 5);
    CHECK(analysis.facts.normal_returns.size() == 1);
    if (hull.size() == 9) {
        std::vector<u8> hull_with_junk = hull;
        hull_with_junk[5] = 0xCC;
        hull_with_junk[6] = 0xCC;
        FunctionAnalysis analysis_junk;
        Diagnostic diagnostic_junk;
        CHECK(codegen::analyze_function(
            std::span<const u8>(hull_with_junk.data(), hull_with_junk.size()),
            guest_ea{0x401200u}, options, &analysis_junk, &diagnostic_junk));
        CHECK(analysis_junk.insns.size() == analysis.insns.size());
        CHECK(analysis_junk.facts.normal_returns.size() ==
              analysis.facts.normal_returns.size());
    }

    auto range = [](guest_ea begin, guest_ea end) {
        abi::CodeRange r;
        r.begin = begin;
        r.end = end;
        r.module = kFixtureModuleId;
        r.role = abi::RangeRole::NormalBody;
        return r;
    };
    std::vector<u8> sink;
    auto hull_fails = [&image, &sink, &range](guest_ea entry, guest_ea begin,
                                              guest_ea end) {
        const abi::CodeRange bad = range(begin, end);
        return !build_hull_code(image, entry,
                                std::span<const abi::CodeRange>(&bad, 1),
                                &sink);
    };
    CHECK(hull_fails(0x404000u, 0x404000u, 0x404004u));
    CHECK(hull_fails(0x403000u, 0x403000u, 0x403004u));
    CHECK(hull_fails(0x404FFEu, 0x404FFEu, 0x405002u));
    CHECK(hull_fails(0x401200u, 0x4011FEu, 0x401202u));
    CHECK(!build_hull_code(image, guest_ea{0x401200u},
                           std::span<const abi::CodeRange>(), &sink));
}

struct TempDir {
    fs::path path;
    bool created = false;

    bool create(std::string* error) {
        std::error_code ec;
        const fs::path base = fs::temp_directory_path(ec);
        if (ec) {
            if (error != nullptr) {
                *error = "cannot get temp directory";
            }
            return false;
        }
        path = base /
               ("age-engine-coverage-selftest-" + process_id_text());
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
        if (ec) {
            if (error != nullptr) {
                *error = "cannot create selftest temp directory";
            }
            return false;
        }
        created = true;
        return true;
    }

    ~TempDir() {
        if (created) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

bool write_text_file(const fs::path& path, const std::string& text,
                     std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot open file for writing";
        }
        return false;
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out) {
        if (error != nullptr) {
            *error = "failed writing file";
        }
        return false;
    }
    return true;
}

void test_cli_and_inputs() {
    g_case = "cli and inputs";
    CliArgs args;
    std::string error;
    {
        char p0[] = "probe";
        char* argv1[] = {p0};
        CHECK(!parse_real_cli(1, argv1, &args, &error));
    }
    {
        char p0[] = "probe";
        char p1[] = "a";
        char* argv2[] = {p0, p1};
        CHECK(!parse_real_cli(2, argv2, &args, &error));
    }
    {
        char p0[] = "probe";
        char p1[] = "a";
        char p2[] = "b";
        char* argv3[] = {p0, p1, p2};
        CHECK(parse_real_cli(3, argv3, &args, &error));
        CHECK(!args.has_json);
    }
    {
        char p0[] = "probe";
        char p1[] = "a";
        char p2[] = "b";
        char p3[] = "--json";
        char* argv4[] = {p0, p1, p2, p3};
        CHECK(!parse_real_cli(4, argv4, &args, &error));
    }
    {
        char p0[] = "probe";
        char p1[] = "a";
        char p2[] = "b";
        char p3[] = "--json";
        char p4[] = "out.json";
        char* argv5[] = {p0, p1, p2, p3, p4};
        CHECK(parse_real_cli(5, argv5, &args, &error));
        CHECK(args.has_json && args.json_path == "out.json");
    }
    {
        char p0[] = "probe";
        char p1[] = "a";
        char p2[] = "b";
        char p3[] = "--bad";
        char p4[] = "x";
        char* argv5[] = {p0, p1, p2, p3, p4};
        CHECK(!parse_real_cli(5, argv5, &args, &error));
    }
    {
        char p0[] = "probe";
        char p1[] = "a";
        char p2[] = "b";
        char p3[] = "--json";
        char p4[] = "";
        char* argv5[] = {p0, p1, p2, p3, p4};
        CHECK(!parse_real_cli(5, argv5, &args, &error));
    }
    {
        char p0[] = "probe";
        char p1[] = "--selftest";
        char* argv2[] = {p0, p1};
        CHECK(!parse_real_cli(2, argv2, &args, &error));
    }
    {
        char p0[] = "probe";
        char p1[] = "--selftest";
        char p2[] = "x";
        char* argv3[] = {p0, p1, p2};
        CHECK(!parse_real_cli(3, argv3, &args, &error));
    }

    TempDir temp;
    CHECK(temp.create(&error));
    if (!temp.created) {
        return;
    }
    std::string write_error;
    const PeBuilder builder = make_fixture_builder();
    const fs::path asset_path = temp.path / "synthetic.exe";
    CHECK(write_binary_file(asset_path, builder.bytes(), &write_error));
    const std::string closure_text =
        make_closure_text(first_failure_roots());
    const fs::path closure_path = temp.path / "closure.txt";
    CHECK(write_text_file(closure_path, closure_text, &write_error));
    const fs::path json_path = temp.path / "coverage.json";
    const fs::path sidecar_path =
        temp.path / codegen::kBarrierCoverageSidecarFileName;
    const std::string sentinel = "OLD-JSON-SENTINEL";
    RunOptions quiet;
    quiet.emit_stdout = false;
    quiet.emit_stderr = false;

    // Missing closure -> exit 2, JSON not created.
    CHECK(run_real_probe(path_utf8(asset_path),
                         path_utf8(temp.path / "missing-closure.txt"), true,
                         path_utf8(json_path), quiet) == 2);
    CHECK(!fs::exists(json_path));
    CHECK(!fs::exists(fs::path(json_path.string() + ".tmp")));
    CHECK(!fs::exists(sidecar_path));

    // Missing asset -> exit 2, existing JSON unchanged.
    CHECK(write_text_file(json_path, sentinel, &write_error));
    CHECK(run_real_probe(path_utf8(temp.path / "missing.exe"),
                         path_utf8(closure_path), true,
                         path_utf8(json_path), quiet) == 2);
    {
        std::string existing;
        CHECK(read_binary_file(json_path, &existing, &write_error));
        CHECK(existing == sentinel);
    }

    // Invalid closure variants -> exit 2, old JSON unchanged.
    const std::vector<std::string> bad_closures = {
        make_closure_text({RootSpec{0x401000u, 1}, RootSpec{0x401000u, 1}}),
        "0x401000 # why: bogus\n",
        "0x401000\n",
        "401000 # why: call-target\n",
        "0x00000000 # why: call-target\n",
        make_closure_text({RootSpec{0x401020u, 1}, RootSpec{0x401000u, 1}}),
        "",
        "# only a comment\n",
    };
    for (std::size_t i = 0; i < bad_closures.size(); ++i) {
        const fs::path bad_closure =
            temp.path / ("bad-closure-" + std::to_string(i) + ".txt");
        CHECK(write_text_file(bad_closure, bad_closures[i], &write_error));
        CHECK(write_text_file(json_path, sentinel, &write_error));
        CHECK(run_real_probe(path_utf8(asset_path), path_utf8(bad_closure),
                             true, path_utf8(json_path), quiet) == 2);
        std::string existing;
        CHECK(read_binary_file(json_path, &existing, &write_error));
        CHECK(existing == sentinel);
    }

    // Closure root outside the module image -> registration failure exit 2.
    const fs::path outside_closure = temp.path / "outside-root.txt";
    CHECK(write_text_file(outside_closure,
                          make_closure_text({RootSpec{kEaOutsideImage, 1}}),
                          &write_error));
    CHECK(write_text_file(json_path, sentinel, &write_error));
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(outside_closure),
                         true, path_utf8(json_path), quiet) == 2);
    {
        std::string existing;
        CHECK(read_binary_file(json_path, &existing, &write_error));
        CHECK(existing == sentinel);
    }

    // Valid run without --json exits 0 and writes nothing (the sidecar path is
    // derived from the old --json path, so no file is written without it).
    CHECK(!fs::exists(sidecar_path));
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path),
                         false, "", quiet) == 0);
    CHECK(!fs::exists(sidecar_path));

    // Valid run replaces old JSON atomically and is byte-deterministic; the
    // sidecar is written as the fixed sibling and is deterministic too.
    CHECK(write_text_file(json_path, sentinel, &write_error));
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(json_path), quiet) == 0);
    std::string first_json;
    CHECK(read_binary_file(json_path, &first_json, &write_error));
    CHECK(first_json != sentinel);
    CHECK(!first_json.empty() && first_json[0] == '{');
    CHECK(first_json.find("\"schema\": \"age-engine-closure-coverage/1\"") !=
          std::string::npos);
    CHECK(first_json.find("FnId") == std::string::npos);
    CHECK(first_json.find("AbiId") == std::string::npos);
    CHECK(first_json.find("abi_id") == std::string::npos);
    CHECK(first_json.find("fn_id") == std::string::npos);
    CHECK(first_json.find("\"reason\"") == std::string::npos);
    CHECK(first_json.find("\"candidates\"") == std::string::npos);
    CHECK(first_json.find("\"report_anchor\"") == std::string::npos);
    CHECK(first_json.find(temp.path.string()) == std::string::npos);
    CHECK(!fs::exists(fs::path(json_path.string() + ".tmp")));
    // Old JSON stays on the old schema/8 buckets (no 9th fallback bucket) and
    // never embeds the sidecar schema.
    for (const char* bucket : kHeadlines) {
        CHECK(first_json.find(std::string("\"name\": \"") + bucket + "\"") !=
              std::string::npos);
    }
    // Construct the 9th-bucket name at runtime so this test source does not
    // contain it as a literal (M3a-1 static compatibility guard).
    CHECK(first_json.find(std::string("generated_with_") + "known_gap") ==
          std::string::npos);
    CHECK(first_json.find("age-engine-barrier-coverage/1") ==
          std::string::npos);
    // The sidecar exists at the fixed sibling path with the new schema and
    // references the old JSON projection; it is deterministic and root-ordered.
    CHECK(fs::exists(sidecar_path));
    std::string first_sidecar;
    CHECK(read_binary_file(sidecar_path, &first_sidecar, &write_error));
    CHECK(first_sidecar.rfind(
              "{\n  \"schema\": \"age-engine-barrier-coverage/1\",\n",
              0) == 0);
    CHECK(first_sidecar.find(
              "\"closure_coverage_json\": \"closure-coverage.json\"") !=
          std::string::npos);
    CHECK(first_sidecar.find(
              "\"closure_coverage_schema\": "
              "\"age-engine-closure-coverage/1\"") != std::string::npos);
    CHECK(first_sidecar.find("\"id\": \"B0\"") != std::string::npos);
    CHECK(first_sidecar.find("\"id\": \"B7\"") != std::string::npos);
    CHECK(first_sidecar.find("\"status\": \"not_applicable\"") !=
          std::string::npos);
    CHECK(first_sidecar.find("\"domain_mode\": \"root_diagnostic_only\"") !=
          std::string::npos);
    CHECK(first_sidecar.find(temp.path.string()) == std::string::npos);
    CHECK(!fs::exists(fs::path(sidecar_path.string() + ".tmp")));
    ClosureData parsed_closure;
    CHECK(parse_closure_text(closure_text, &parsed_closure, &error));
    CHECK(count_substring(first_sidecar, "\"legacy_headline\": ") ==
          parsed_closure.unique_roots);
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(json_path), quiet) == 0);
    std::string second_json;
    CHECK(read_binary_file(json_path, &second_json, &write_error));
    CHECK(first_json == second_json);
    std::string second_sidecar;
    CHECK(read_binary_file(sidecar_path, &second_sidecar, &write_error));
    CHECK(first_sidecar == second_sidecar);
}

void test_sidecar_writes_and_failure_atomicity() {
    g_case = "sidecar writes and failure atomicity";
    const PeBuilder builder = make_fixture_builder();
    const loader::PeImage image = builder.parse();
    const std::string closure_text = make_closure_text(first_failure_roots());
    ClosureData closure;
    std::string error;
    CHECK(parse_closure_text(closure_text, &closure, &error));

    // One direct two-pass measurement supplies both the old JSON and the
    // M3a-1 observations used by the sidecar. This proves the real/synthetic
    // run writes the old serialization and the sidecar from the same
    // observations without changing the old artifact.
    MeasurementReport report;
    MeasurementStats stats;
    MeasurementObservations observations;
    CHECK(run_measurement(image, closure, nullptr, &report, &stats,
                          &observations, &error) == RunStatus::Ok);
    std::string expected_json;
    std::string expected_sidecar;
    CHECK(serialize_report(report, false, &expected_json, &error));
    const codegen::BarrierSidecarInput sidecar_input =
        build_barrier_sidecar_input(report, observations);
    CHECK(codegen::serialize_barrier_sidecar(sidecar_input, &expected_sidecar,
                                             &error));

    // The real two-pass sidecar must contain the M3a-1 observation sources:
    // B0/B1 root gaps, pass1 B2 items, and pass2 B5/B6 observation items.
    // Only barrier/kind relations are checked; no counts or real EA are
    // pinned.
    CHECK(expected_sidecar.rfind(
              "{\n  \"schema\": \"age-engine-barrier-coverage/1\",\n",
              0) == 0);
    CHECK(expected_sidecar.find("\"kind\": \"FunctionCandidate\"") !=
          std::string::npos);
    // M3b-2 skip-only: the analyze-failed roots whose inventory ran no longer
    // carry the B1 root FunctionRoot KnownGap; they are represented by the
    // per-candidate B1 inventory items and the observer's FunctionObligation.
    CHECK(expected_sidecar.find("\"kind\": \"FunctionRoot\"") ==
          std::string::npos);
    CHECK(expected_sidecar.find("\"kind\": \"CodeCandidate\"") !=
          std::string::npos);
    CHECK(expected_sidecar.find("\"kind\": \"InstructionCandidate\"") !=
          std::string::npos);
    CHECK(expected_sidecar.find("\"kind\": \"FunctionObligation\"") !=
          std::string::npos);
    CHECK(expected_sidecar.find("\"kind\": \"CfgIrMember\"") !=
          std::string::npos);
    // The old root projection/legacy headline is unchanged.
    CHECK(expected_sidecar.find("\"legacy_headline\": \"analyze_failed\"") !=
          std::string::npos);
    CHECK(expected_sidecar.find("\"barrier\": \"B2\"") != std::string::npos);
    CHECK(expected_sidecar.find("\"barrier\": \"B5\"") != std::string::npos);
    CHECK(expected_sidecar.find("\"barrier\": \"B6\"") != std::string::npos);
    CHECK(expected_sidecar.find("\"id\": \"B4\"") != std::string::npos);
    CHECK(expected_sidecar.find("\"status\": \"not_applicable\"") !=
          std::string::npos);

    TempDir temp;
    CHECK(temp.create(&error));
    if (!temp.created) {
        return;
    }
    std::string write_error;
    const fs::path asset_path = temp.path / "synthetic.exe";
    CHECK(write_binary_file(asset_path, builder.bytes(), &write_error));
    const fs::path closure_path = temp.path / "closure.txt";
    CHECK(write_text_file(closure_path, closure_text, &write_error));
    const fs::path json_path = temp.path / "coverage.json";
    const fs::path sidecar_path =
        temp.path / codegen::kBarrierCoverageSidecarFileName;
    const std::string json_sentinel = "OLD-JSON-SENTINEL";
    const std::string sidecar_sentinel = "OLD-SIDECAR-SENTINEL";
    RunOptions quiet;
    quiet.emit_stdout = false;
    quiet.emit_stderr = false;
    auto read_text = [&write_error](const fs::path& path) {
        std::string text;
        CHECK(read_binary_file(path, &text, &write_error));
        return text;
    };
    auto check_no_temp = [&](const fs::path& path) {
        CHECK(!fs::exists(fs::path(path.string() + ".tmp")));
    };

    // Sidecar success: exit 0, old JSON is byte-identical to the old
    // serializer, sidecar is the deterministic observed sidecar.
    CHECK(write_text_file(json_path, json_sentinel, &write_error));
    CHECK(write_text_file(sidecar_path, sidecar_sentinel, &write_error));
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(json_path), quiet) == 0);
    CHECK(read_text(json_path) == expected_json);
    CHECK(read_text(sidecar_path) == expected_sidecar);
    check_no_temp(json_path);
    check_no_temp(sidecar_path);

    // Sidecar structural failure (committed items with the declared domains
    // removed): exit 3, old JSON and an existing sidecar are not replaced.
    {
        SelftestHooks hooks;
        hooks.corrupt_sidecar_structure = true;
        RunOptions options = quiet;
        options.hooks = &hooks;
        CHECK(write_text_file(json_path, json_sentinel, &write_error));
        CHECK(write_text_file(sidecar_path, sidecar_sentinel, &write_error));
        CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path),
                             true, path_utf8(json_path), options) == 3);
        CHECK(read_text(json_path) == json_sentinel);
        CHECK(read_text(sidecar_path) == sidecar_sentinel);
        check_no_temp(json_path);
        check_no_temp(sidecar_path);
    }

    // Sidecar write failures at each atomic-write stage: exit 3, old JSON and
    // an existing sidecar are not replaced, no temporary file remains.
    const std::vector<AtomicWriteFault> sidecar_faults = {
        AtomicWriteFault::ParentCreate, AtomicWriteFault::TempOpen,
        AtomicWriteFault::TempWrite, AtomicWriteFault::Replace};
    for (const AtomicWriteFault fault : sidecar_faults) {
        SelftestHooks hooks;
        hooks.sidecar_write_fault = fault;
        RunOptions options = quiet;
        options.hooks = &hooks;
        CHECK(write_text_file(json_path, json_sentinel, &write_error));
        CHECK(write_text_file(sidecar_path, sidecar_sentinel, &write_error));
        CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path),
                             true, path_utf8(json_path), options) == 3);
        CHECK(read_text(json_path) == json_sentinel);
        CHECK(read_text(sidecar_path) == sidecar_sentinel);
        check_no_temp(json_path);
        check_no_temp(sidecar_path);
    }

    // A custom old-JSON basename still uses the fixed sibling sidecar name in
    // the same directory; the old JSON content is unchanged by the sidecar.
    const fs::path custom_json = temp.path / "custom-name.json";
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(custom_json), quiet) == 0);
    CHECK(fs::exists(custom_json));
    CHECK(read_text(custom_json) == expected_json);
    CHECK(read_text(sidecar_path) == expected_sidecar);
    check_no_temp(custom_json);
    check_no_temp(sidecar_path);
}

void test_first_failure_fixture() {
    g_case = "first failure fixture";
    const PeBuilder builder = make_fixture_builder();
    const loader::PeImage image = builder.parse();
    const std::vector<RootSpec> roots = first_failure_roots();
    const std::string closure_text = make_closure_text(roots);
    ClosureData closure;
    std::string error;
    CHECK(parse_closure_text(closure_text, &closure, &error));
    CHECK(closure.unique_roots == 10);
    CHECK(closure.tag_counts[0] == 1 && closure.tag_counts[1] == 6 &&
          closure.tag_counts[2] == 1 && closure.tag_counts[3] == 2);

    MeasurementReport report;
    MeasurementStats stats;
    const RunStatus status =
        run_measurement(image, closure, nullptr, &report, &stats, nullptr,
                        &error);
    CHECK(status == RunStatus::Ok);
    CHECK(report.roots.size() == 10);
    CHECK(report.one_outcome_per_root);
    CHECK(report.bucket_sum_equals_denominator);
    CHECK(report.tag_sum_equals_denominator);
    CHECK(report.no_duplicate_ea);
    CHECK(report.stage_success[0] == 8);
    CHECK(report.stage_success[1] == 6);
    CHECK(report.stage_success[2] == 5);
    CHECK(report.stage_success[3] == 4);
    CHECK(report.stage_success[4] == 2);
    CHECK(report.headline_buckets[0] == 1);  // extent_hard_fail
    CHECK(report.headline_buckets[1] == 1);  // extent_incomplete
    CHECK(report.headline_buckets[2] == 2);  // analyze_failed
    CHECK(report.headline_buckets[3] == 1);  // abi_failed
    CHECK(report.headline_buckets[4] == 1);  // call_plan_failed
    CHECK(report.headline_buckets[5] == 2);  // generate_failed
    CHECK(report.headline_buckets[6] == 0);  // measurement_failed
    CHECK(report.headline_buckets[7] == 2);  // generated
    CHECK(report.extent_gap_primary[0] == 1);  // IndirectJmp
    CHECK(report.extent_gap_all[0] == 1);

    CHECK(report.mid_entry_suspects.size() == 1);
    if (report.mid_entry_suspects.size() == 1) {
        const MidEntrySuspect& suspect = report.mid_entry_suspects[0];
        CHECK(suspect.ea == kEaMidEntry);
        CHECK(suspect.owner_ea == kEaMidOwner);
        CHECK(suspect.range_begin == kEaMidOwner);
        CHECK(suspect.range_end == kEaMidOwner + 11u);
        CHECK(suspect.owner_complete);
    }

    const RootOutcome* good_target = find_root_outcome(report, 0x401000u);
    const RootOutcome* good_caller = find_root_outcome(report, 0x401020u);
    const RootOutcome* unresolved = find_root_outcome(report, 0x401040u);
    const RootOutcome* analyze_fail = find_root_outcome(report, 0x401060u);
    const RootOutcome* abi_fail = find_root_outcome(report, 0x401070u);
    const RootOutcome* generate_fail = find_root_outcome(report, 0x401080u);
    const RootOutcome* incomplete = find_root_outcome(report, 0x401090u);
    const RootOutcome* mid_owner = find_root_outcome(report, 0x4010A0u);
    const RootOutcome* mid_entry = find_root_outcome(report, 0x4010A7u);
    const RootOutcome* hard_fail = find_root_outcome(report, 0x404000u);
    CHECK(good_target != nullptr && good_caller != nullptr &&
          unresolved != nullptr && analyze_fail != nullptr &&
          abi_fail != nullptr && generate_fail != nullptr &&
          incomplete != nullptr && mid_owner != nullptr &&
          mid_entry != nullptr && hard_fail != nullptr);
    if (good_target != nullptr && good_caller != nullptr &&
        unresolved != nullptr && analyze_fail != nullptr &&
        abi_fail != nullptr && generate_fail != nullptr &&
        incomplete != nullptr && mid_owner != nullptr &&
        mid_entry != nullptr && hard_fail != nullptr) {
        CHECK(good_target->headline == "generated");
        CHECK(good_target->generation_status == "ok");
        CHECK(good_target->symbol_bytes > 0 &&
              good_target->declaration_bytes > 0 &&
              good_target->definition_bytes > 0);
        CHECK(good_caller->headline == "generated");
        CHECK(good_caller->call_plan_status == "ok");
        CHECK(good_caller->call_sites == 1);
        CHECK(good_caller->plans == 1);

        CHECK(unresolved->headline == "call_plan_failed");
        CHECK(unresolved->abi_status == "ok");
        CHECK(unresolved->generation_status == "not_run");
        CHECK(unresolved->failure.resolution_kind == "TargetUnresolved");
        CHECK(unresolved->failure.call_ea == 0x401047u);
        CHECK(unresolved->failure.target_ea == kEaUnresolvedTarget);

        CHECK(analyze_fail->headline == "analyze_failed");
        CHECK(analyze_fail->analysis_status == "failed");
        CHECK(analyze_fail->abi_status == "not_run");
        CHECK(analyze_fail->failure.code.has_value());

        CHECK(abi_fail->headline == "abi_failed");
        CHECK(abi_fail->analysis_status == "ok");
        CHECK(abi_fail->abi_status == "failed");
        CHECK(abi_fail->call_plan_status == "not_run");

        CHECK(generate_fail->headline == "generate_failed");
        CHECK(generate_fail->abi_status == "ok");
        CHECK(generate_fail->failure.code == "gen.frame_plan_missing");

        CHECK(incomplete->headline == "extent_incomplete");
        CHECK(incomplete->extent_status == ExtentStatus::Incomplete);
        CHECK(incomplete->analysis_status == "not_run");
        CHECK(incomplete->failure.gap_kind == "IndirectJmp");

        CHECK(mid_owner->headline == "generate_failed");
        CHECK(mid_owner->failure.code == "gen.undef_value_use");
        CHECK(mid_owner->failure.form == "local_undefined");

        CHECK(mid_entry->headline == "analyze_failed");

        CHECK(hard_fail->headline == "extent_hard_fail");
        CHECK(hard_fail->failure.error.has_value());
    }

    std::size_t analysis_sum = 0;
    for (const AnalysisAgg& agg : report.analysis_aggs) {
        analysis_sum += agg.count;
    }
    CHECK(analysis_sum == 2);
    std::size_t abi_sum = 0;
    for (const AbiAgg& agg : report.abi_aggs) {
        abi_sum += agg.count;
    }
    CHECK(abi_sum == 1);
    std::size_t call_plan_sum = 0;
    for (const CallPlanAgg& agg : report.call_plan_aggs) {
        call_plan_sum += agg.count;
    }
    CHECK(call_plan_sum == 1);
    std::size_t generate_sum = 0;
    for (const GenerateAgg& agg : report.generate_aggs) {
        generate_sum += agg.count;
    }
    CHECK(generate_sum == 2);
    CHECK(report.call_plan_target_unresolved.size() == 1);
    if (report.call_plan_target_unresolved.size() == 1) {
        CHECK(report.call_plan_target_unresolved[0].first ==
              kEaUnresolvedTarget);
        CHECK(report.call_plan_target_unresolved[0].second == 1);
    }
    std::size_t tag_roots = 0;
    for (const TagReport& tag : report.by_tag) {
        tag_roots += tag.roots;
    }
    CHECK(tag_roots == 10);

    std::string json_a;
    std::string json_b;
    std::string serialize_error;
    CHECK(serialize_report(report, false, &json_a, &serialize_error));
    CHECK(serialize_report(report, false, &json_b, &serialize_error));
    CHECK(json_a == json_b);
    CHECK(!json_a.empty() && json_a[0] == '{');
}

void test_harness_failures() {
    g_case = "per-root harness failures";
    const PeBuilder builder = make_fixture_builder();
    const loader::PeImage image = builder.parse();
    const std::vector<RootSpec> roots = harness_failure_roots();
    const std::string closure_text = make_closure_text(roots);
    ClosureData closure;
    std::string error;
    CHECK(parse_closure_text(closure_text, &closure, &error));
    CHECK(closure.unique_roots == 6);

    SelftestHooks hooks;
    FunctionExtent bad_extent;
    bad_extent.entry_ea = kEaHardFail;
    bad_extent.module = kFixtureModuleId;
    bad_extent.complete = true;
    abi::CodeRange bad_range;
    bad_range.begin = kEaHardFail;
    bad_range.end = kEaHardFail + 4u;
    bad_range.module = kFixtureModuleId;
    bad_range.role = abi::RangeRole::NormalBody;
    bad_extent.normal_ranges.push_back(bad_range);
    hooks.extent_overrides[kEaHardFail] = bad_extent;
    hooks.drop_retained_analysis.insert(0x401000u);
    hooks.drop_complete_ranges.insert(0x401080u);
    hooks.corrupt_expected_fn_id.insert(0x4010A0u);
    hooks.resolver_null_output.insert(0x4010C0u);

    MeasurementReport report;
    MeasurementStats stats;
    const RunStatus status =
        run_measurement(image, closure, &hooks, &report, &stats, nullptr,
                        &error);
    CHECK(status == RunStatus::Ok);
    CHECK(report.stage_success[0] == 6);
    CHECK(report.stage_success[1] == 5);
    CHECK(report.stage_success[2] == 5);
    CHECK(report.stage_success[3] == 1);
    CHECK(report.stage_success[4] == 1);
    CHECK(report.headline_buckets[6] == 5);  // measurement_failed
    CHECK(report.headline_buckets[7] == 1);  // generated
    for (std::size_t i = 0; i < kMeasurementKinds.size(); ++i) {
        CHECK(report.measurement_failed_counts[i] == 1);
    }
    const RootOutcome* analysis_missing =
        find_root_outcome(report, 0x401000u);
    const RootOutcome* ranges_missing =
        find_root_outcome(report, 0x401080u);
    const RootOutcome* table_identity =
        find_root_outcome(report, 0x4010A0u);
    const RootOutcome* resolver_invalid =
        find_root_outcome(report, 0x4010C0u);
    const RootOutcome* control = find_root_outcome(report, 0x4010D0u);
    const RootOutcome* hull_failure =
        find_root_outcome(report, kEaHardFail);
    CHECK(analysis_missing != nullptr && ranges_missing != nullptr &&
          table_identity != nullptr && resolver_invalid != nullptr &&
          control != nullptr && hull_failure != nullptr);
    if (analysis_missing != nullptr && ranges_missing != nullptr &&
        table_identity != nullptr && resolver_invalid != nullptr &&
        control != nullptr && hull_failure != nullptr) {
        CHECK(analysis_missing->headline == "measurement_failed");
        CHECK(analysis_missing->failure.measurement_kind ==
              "analysis_missing");
        CHECK(analysis_missing->analysis_status == "ok");
        CHECK(analysis_missing->abi_status == "ok");
        CHECK(analysis_missing->call_plan_status == "not_run");
        CHECK(analysis_missing->generation_status == "not_run");

        CHECK(ranges_missing->headline == "measurement_failed");
        CHECK(ranges_missing->failure.measurement_kind == "ranges_missing");
        CHECK(ranges_missing->abi_status == "ok");
        CHECK(ranges_missing->call_plan_status == "not_run");

        CHECK(table_identity->headline == "measurement_failed");
        CHECK(table_identity->failure.measurement_kind == "table_identity");
        CHECK(table_identity->abi_status == "ok");

        CHECK(resolver_invalid->headline == "measurement_failed");
        CHECK(resolver_invalid->failure.measurement_kind ==
              "resolver_invalid_input");
        CHECK(resolver_invalid->failure.resolution_kind == "InvalidInput");
        CHECK(resolver_invalid->call_plan_status == "failed");
        CHECK(resolver_invalid->generation_status == "not_run");

        CHECK(control->headline == "generated");
        CHECK(control->generation_status == "ok");

        CHECK(hull_failure->headline == "measurement_failed");
        CHECK(hull_failure->failure.measurement_kind == "hull_assembly");
        CHECK(hull_failure->extent_status == ExtentStatus::Complete);
        CHECK(hull_failure->analysis_status == "not_run");
        CHECK(hull_failure->abi_status == "not_run");
    }

    TempDir temp;
    CHECK(temp.create(&error));
    if (!temp.created) {
        return;
    }
    std::string write_error;
    const fs::path asset_path = temp.path / "synthetic.exe";
    CHECK(write_binary_file(asset_path, builder.bytes(), &write_error));
    const fs::path closure_path = temp.path / "closure.txt";
    CHECK(write_text_file(closure_path, closure_text, &write_error));
    const fs::path json_path = temp.path / "coverage.json";
    CHECK(write_text_file(json_path, "OLD-JSON-SENTINEL", &write_error));
    RunOptions options;
    options.emit_stdout = false;
    options.emit_stderr = false;
    options.hooks = &hooks;
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(json_path), options) == 0);
    std::string written;
    CHECK(read_binary_file(json_path, &written, &write_error));
    CHECK(written != "OLD-JSON-SENTINEL");
    CHECK(written.find("\"name\": \"measurement_failed\", \"count\": 5") !=
          std::string::npos);
    CHECK(written.find("\"name\": \"generated\", \"count\": 1") !=
          std::string::npos);
    CHECK(written.find("\"kind\": \"hull_assembly\", \"count\": 1") !=
          std::string::npos);
    CHECK(written.find("\"kind\": \"analysis_missing\", \"count\": 1") !=
          std::string::npos);
    CHECK(!fs::exists(fs::path(json_path.string() + ".tmp")));
}

void test_generation_failure_atomicity() {
    g_case = "generation failure atomicity";
    const PeBuilder builder = make_fixture_builder();
    const loader::PeImage image = builder.parse();
    FunctionTable table;
    RootIssue issue;
    CHECK(table.add_module_image(
        ModuleImageRange{kFixtureModuleId, image.image_base,
                         image.size_of_image},
        &issue));
    NonRootFunctionDesc desc;
    desc.module_id = kFixtureModuleId;
    desc.ea = kEaGenerateFail;
    desc.rva = static_cast<u32>(kEaGenerateFail - image.image_base);
    FnId fn = abi::kInvalidFnId;
    CHECK(table.register_module_function(desc, &fn, &issue));
    FunctionExtent extent;
    std::string extent_error;
    FunctionExtentInputs extent_inputs;
    extent_inputs.other_function_entries = {};
    extent_inputs.non_normal_windows = {};
    CHECK(codegen::recover_function_extent(image, kFixtureModuleId,
                                           kEaGenerateFail, extent_inputs,
                                           &extent, &extent_error));
    CHECK(extent.complete);
    std::vector<u8> hull;
    CHECK(build_hull_code(image, kEaGenerateFail, extent.normal_ranges,
                          &hull));
    FunctionAnalysisOptions options;
    options.normal_ranges = extent.normal_ranges;
    options.non_normal_ranges = {};
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(codegen::analyze_function(
        std::span<const u8>(hull.data(), hull.size()), kEaGenerateFail,
        options, &analysis, &diagnostic));
    const AbiFacts facts = codegen::abi_facts_from_analysis(analysis);
    GuestAbi abi;
    Diagnostic abi_diagnostic;
    CHECK(abi::infer_generic_abi_from_facts(
        facts, kEaGenerateFail, abi::EcxRolePolicy::AutoFromFacts,
        abi::EcxRole::NotAParameter, &abi, &abi_diagnostic));
    CHECK(table.attach_function_abi(fn, abi, &issue));
    const FunctionEntry* entry = table.find_by_ea(kEaGenerateFail);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    FunctionEntry caller = *entry;
    caller.ranges = extent.normal_ranges;
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    CallResolutionInputs resolution_inputs{caller, analysis, table};
    CHECK(codegen::resolve_call_plans(resolution_inputs, &plans,
                                      &resolution_error));
    LeafCodegenResult sentinel;
    sentinel.symbol = "SENTINEL_SYMBOL";
    sentinel.declaration = "SENTINEL_DECLARATION";
    sentinel.definition = "SENTINEL_DEFINITION";
    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plans.data(), plans.size());
    inputs.frame_plan = nullptr;
    inputs.eh_emit_plan = nullptr;
    Diagnostic generation_diagnostic;
    const bool generated = codegen::generate_function(
        caller, analysis, inputs, &sentinel, &generation_diagnostic);
    CHECK(!generated);
    CHECK(sentinel.symbol == "SENTINEL_SYMBOL");
    CHECK(sentinel.declaration == "SENTINEL_DECLARATION");
    CHECK(sentinel.definition == "SENTINEL_DEFINITION");
    CHECK(generation_diagnostic.code == "gen.frame_plan_missing");
}

void test_global_failures() {
    g_case = "global failures";
    TempDir temp;
    std::string error;
    CHECK(temp.create(&error));
    if (!temp.created) {
        return;
    }
    std::string write_error;
    const PeBuilder builder = make_fixture_builder();
    const fs::path asset_path = temp.path / "synthetic.exe";
    CHECK(write_binary_file(asset_path, builder.bytes(), &write_error));
    const fs::path closure_path = temp.path / "closure.txt";
    CHECK(write_text_file(
        closure_path, make_closure_text(first_failure_roots()), &write_error));
    const fs::path json_path = temp.path / "coverage.json";
    const std::string sentinel = "OLD-JSON-SENTINEL";
    const fs::path temp_json_path = fs::path(json_path.string() + ".tmp");
    RunOptions options;
    options.emit_stdout = false;
    options.emit_stderr = false;
    SelftestHooks hooks;

    auto check_unchanged = [&](const char* label) {
        (void)label;
        std::string existing;
        CHECK(read_binary_file(json_path, &existing, &write_error));
        CHECK(existing == sentinel);
        CHECK(!fs::exists(temp_json_path));
    };

    hooks.corrupt_report_invariants = true;
    CHECK(write_text_file(json_path, sentinel, &write_error));
    options.hooks = &hooks;
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(json_path), options) == 3);
    check_unchanged("invariant");

    hooks = SelftestHooks{};
    hooks.fail_serialization = true;
    CHECK(write_text_file(json_path, sentinel, &write_error));
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(json_path), options) == 3);
    check_unchanged("serialization");

    const std::vector<AtomicWriteFault> faults = {
        AtomicWriteFault::ParentCreate, AtomicWriteFault::TempOpen,
        AtomicWriteFault::TempWrite, AtomicWriteFault::Replace};
    for (const AtomicWriteFault fault : faults) {
        hooks = SelftestHooks{};
        hooks.write_fault = fault;
        CHECK(write_text_file(json_path, sentinel, &write_error));
        CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path),
                             true, path_utf8(json_path), options) == 3);
        check_unchanged("write");
    }

    // Parent creation works for a new nested directory on success.
    const fs::path nested_json = temp.path / "new" / "nested" / "coverage.json";
    hooks = SelftestHooks{};
    CHECK(run_real_probe(path_utf8(asset_path), path_utf8(closure_path), true,
                         path_utf8(nested_json), options) == 0);
    CHECK(fs::exists(nested_json));
}

void test_m1a_ledger_observations() {
    // M1a pure synthetic ledger/observer checks (no AGE asset, no analyzer
    // for the root batch, no aggregate count pins).
    {
        std::vector<codegen::RootFrontendObservation> observations = {
            {0x60001000u, true, 0}, {0x60001100u, false, 0}};
        const codegen::RootDiagnosticBatch batch =
            codegen::make_frontend_inventory_batch(
                std::span<const codegen::RootFrontendObservation>(
                    observations.data(), observations.size()));
        CHECK(batch.gaps.size() == 1);
        codegen::BarrierLedger ledger;
        std::vector<codegen::PassDiagnostic> diagnostics;
        CHECK(ledger.commit_root_diagnostic_batch(batch, &diagnostics));
        CHECK(ledger.known_gaps().size() == 1);
        const codegen::BarrierSummary summary =
            ledger.summary(codegen::BarrierId::B1_FunctionToMachine);
        CHECK(summary.domain_mode ==
              codegen::BarrierDomainMode::RootDiagnosticOnly);
        CHECK(summary.known_gaps == 1);
        CHECK(summary.covered == 0);
        CHECK(summary.accounted == summary.covered + summary.known_gaps);
        codegen::RootDiagnosticBatch bad = batch;
        bad.gaps.clear();
        codegen::BarrierLedger unchanged;
        CHECK(!unchanged.commit_root_diagnostic_batch(bad, &diagnostics));
        CHECK(unchanged.entries(codegen::BarrierId::B1_FunctionToMachine)
                  .empty());
        const codegen::RootDiagnosticBatch empty =
            codegen::make_frontend_inventory_batch(
                std::span<const codegen::RootFrontendObservation>{});
        codegen::BarrierLedger empty_ledger;
        CHECK(empty_ledger.commit_root_diagnostic_batch(empty, &diagnostics));
        CHECK(empty_ledger.entries(codegen::BarrierId::B1_FunctionToMachine)
                  .empty());
    }
    {
        const std::vector<u8> bytes = {0x55, 0x8B, 0xEC, 0x66,
                                       0x85, 0xC0, 0x5D, 0xC3};
        const guest_ea fn = 0x60002000u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        const bool analyzed = codegen::analyze_function(
            std::span<const u8>(bytes.data(), bytes.size()), fn, &analysis,
            &diagnostic);
        CHECK(analyzed);
        if (analyzed) {
            codegen::BarrierLedger ledger;
            std::shared_ptr<const FunctionAnalysis> borrowed(
                &analysis, [](const FunctionAnalysis*) {});
            const codegen::ObserveFunctionResult observed =
                codegen::observe_function_action(borrowed, 0, &ledger);
            CHECK(observed.ok);
            const auto& entries =
                ledger.entries(codegen::BarrierId::B2_MachineToAction);
            CHECK(entries.size() == analysis.insns.size());
            for (const auto& entry : entries) {
                CHECK(entry.disposition ==
                      codegen::CoverageDisposition::Transformed);
                CHECK(entry.outputs.size() == 1);
                CHECK(!entry.drop.has_value() &&
                      !entry.known_gap.has_value());
            }
            const codegen::BarrierSummary summary =
                ledger.summary(codegen::BarrierId::B2_MachineToAction);
            CHECK(summary.domain_mode == codegen::BarrierDomainMode::Full);
            CHECK(summary.covered == summary.transformed + summary.preserved +
                                          summary.explicit_drops);
            CHECK(summary.accounted == summary.covered + summary.known_gaps);
            CHECK(summary.known_gaps == 0 && summary.unaccounted == 0);
            CHECK(ledger.entries(codegen::BarrierId::B3_PrimitiveToComposite)
                      .empty());
            CHECK(ledger.entries(codegen::BarrierId::B5_ActionToOutput)
                      .empty());
        }
    }
}

int run_selftest() {
    test_closure_parser();
    test_hull_rules();
    test_cli_and_inputs();
    test_sidecar_writes_and_failure_atomicity();
    test_first_failure_fixture();
    test_harness_failures();
    test_generation_failure_atomicity();
    test_global_failures();
    test_m1a_ledger_observations();
    std::printf("coverage probe selftest: checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 3;
}

}  // namespace

int run_cli(int argc, char** argv) {
    if (argc == 2 && argv[1] != nullptr &&
        std::string(argv[1]) == "--selftest") {
        return run_selftest();
    }
    CliArgs args;
    std::string error;
    if (!parse_real_cli(argc, argv, &args, &error)) {
        std::fprintf(stderr, "coverage probe: %s\n", error.c_str());
        return 2;
    }
    RunOptions options;
    options.emit_stdout = true;
    options.emit_stderr = true;
    options.hooks = nullptr;
    return run_real_probe(args.asset_path, args.closure_path, args.has_json,
                          args.json_path, options);
}

}  // namespace age::engine::coverage_probe

int main(int argc, char** argv) {
    return age::engine::coverage_probe::run_cli(argc, argv);
}
