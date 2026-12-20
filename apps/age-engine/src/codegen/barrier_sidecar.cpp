// Module 03 M3a-1 barrier-coverage sidecar serializer
// (design-03-m3-coverage §4.2/§4.5/§4.6).
#include "codegen/barrier_sidecar.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace age::engine::codegen {
namespace {

std::string json_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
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

std::string hex_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(ea));
    return std::string(buffer);
}

std::string jea(guest_ea ea) {
    return jstr(hex_ea(ea));
}

const char* evidence_kind_name(EvidenceKind kind) {
    switch (kind) {
        case EvidenceKind::None: return "None";
        case EvidenceKind::Padding: return "Padding";
        case EvidenceKind::Data: return "Data";
        case EvidenceKind::Unreachable: return "Unreachable";
        case EvidenceKind::Alignment: return "Alignment";
        case EvidenceKind::WindowExclusion: return "WindowExclusion";
        case EvidenceKind::AbiStructural: return "AbiStructural";
        case EvidenceKind::ConsumedByCall: return "ConsumedByCall";
        case EvidenceKind::NoEffect: return "NoEffect";
        case EvidenceKind::Other: return "Other";
    }
    return "";
}

const char* effect_proof_kind_name(EffectProofKind kind) {
    switch (kind) {
        case EffectProofKind::None: return "None";
        case EffectProofKind::NoObservableEffect: return "NoObservableEffect";
        case EffectProofKind::CoveredByOverwrite: return "CoveredByOverwrite";
        case EffectProofKind::Unreachable: return "Unreachable";
        case EffectProofKind::FailClosed: return "FailClosed";
        case EffectProofKind::SafetyProof: return "SafetyProof";
        case EffectProofKind::UnsupportedProof: return "UnsupportedProof";
    }
    return "";
}

const char* policy_id_name(PolicyId id) {
    switch (id) {
        case PolicyId::None: return "None";
        case PolicyId::M1aDefault: return "M1aDefault";
    }
    return "None";
}

std::string domain_id_name(InputDomainId id) {
    switch (id) {
        case InputDomainId::None: return "None";
        case InputDomainId::B0_FunctionCandidates:
            return "B0.FunctionCandidates";
        case InputDomainId::B0_CodeCandidates: return "B0.CodeCandidates";
        case InputDomainId::B1_FrontendAnalyzeFailedRoots:
            return "B1.FrontendAnalyzeFailedRoots";
        case InputDomainId::B1_InstructionCandidates:
            return "B1.InstructionCandidates";
        case InputDomainId::B1_CfgIrObligations:
        case InputDomainId::B1_CfgIrMembers: return "B1.CfgIr";
        case InputDomainId::B2_FunctionMachineInstructions:
            return "B2.FunctionMachineInstructions";
        case InputDomainId::B4_CallActions: return "B4.CallActions";
        case InputDomainId::B4_PlanBoundActions:
            return "B4.PlanBoundActions";
        case InputDomainId::B5_LowerableActions:
            return "B5.LowerableActions";
        case InputDomainId::B6_OutNodes: return "B6.OutNodes";
        case InputDomainId::B7_DataObjects: return "B7.DataObjects";
        case InputDomainId::B3_PrimitiveActions:
            return "B3.PrimitiveActions";
    }
    return "None";
}

void append_hex_ea(std::string* out, guest_ea ea) {
    *out += jstr(hex_ea(ea));
}

void append_single_source(std::string* out, const SourceRef& source) {
    *out += "{\"ea\": ";
    append_hex_ea(out, source.ea);
    *out += ", \"length\": " + std::to_string(source.length) + "}";
}

void append_sources(std::string* out, const std::vector<SourceRef>& sources) {
    *out += "[";
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (i != 0) {
            *out += ", ";
        }
        append_single_source(out, sources[i]);
    }
    *out += "]";
}

struct Record {
    BarrierId barrier = BarrierId::None;
    ItemId item;
    std::vector<SourceRef> sources;
    CoverageDisposition disposition = CoverageDisposition::Unaccounted;
    PassId pass;
    bool committed = true;
    std::vector<action::NodeId> outputs;
    std::vector<CoverageOutputRef> output_refs;
    std::optional<DropDecision> drop;
    std::optional<KnownGap> gap;
    std::optional<BarrierId> forward_to;
    bool terminal_legal = false;
    UnaccountedReason reason = UnaccountedReason::None;
    Owner owner = Owner::Unknown;
};

Owner resolved_owner(Owner owner, const std::optional<DropDecision>& drop,
                     const std::optional<KnownGap>& gap, BarrierId barrier,
                     CoverageDisposition disposition) {
    if (owner != Owner::Unknown) {
        return owner;
    }
    if (drop.has_value() && drop->owner != Owner::Unknown) {
        return drop->owner;
    }
    if (gap.has_value() && gap->owner != Owner::Unknown) {
        return gap->owner;
    }
    if (disposition == CoverageDisposition::Unaccounted) {
        return Owner::Unknown;  // M5: caller must provide a concrete owner
    }
    const BarrierSpec* spec = find_barrier_spec(barrier);
    return spec != nullptr ? spec->default_owner : Owner::Module03;
}

Record record_from_entry(const CoverageLedgerEntry& entry, std::string* error) {
    Record record;
    record.barrier = entry.barrier;
    record.item = entry.item;
    record.sources = entry.sources;
    record.disposition = entry.disposition;
    record.pass = entry.disposer;
    record.committed = true;
    record.outputs = entry.outputs;
    record.output_refs = entry.output_refs;
    record.drop = entry.drop_decision;
    record.gap = entry.known_gap;
    record.forward_to = entry.forward_to;
    record.terminal_legal = entry.terminal_legal;
    record.reason = entry.reason;
    record.owner = resolved_owner(entry.owner, record.drop, record.gap,
                                  entry.barrier, record.disposition);
    if (record.disposition == CoverageDisposition::Unaccounted &&
        record.owner == Owner::Unknown) {
        if (error != nullptr) {
            *error = "committed Unaccounted item has Unknown owner: " +
                     item_id_text(entry.item);
        }
    }
    if (record.disposition == CoverageDisposition::ExplicitDrop &&
        !record.drop.has_value()) {
        record.drop = std::nullopt;  // missing full decision is detected later
    }
    return record;
}

Record record_from_item(const BarrierId barrier, const CoverageItem& item,
                        const PassId& pass, bool committed,
                        std::string* error) {
    Record record;
    record.barrier = barrier != BarrierId::None ? barrier : item.barrier;
    record.item = item.item;
    record.sources = item.sources;
    record.disposition = item.disposition;
    record.pass = item.disposer.empty() ? pass : item.disposer;
    record.committed = committed;
    record.outputs = item.outputs;
    record.output_refs = item.output_refs;
    record.drop = item.drop;
    record.gap = item.known_gap;
    record.forward_to = item.forward_to;
    record.terminal_legal = item.terminal_legal;
    record.reason = item.reason;
    record.owner = resolved_owner(item.owner, record.drop, record.gap,
                                  record.barrier, record.disposition);
    if (record.owner == Owner::Unknown) {
        if (error != nullptr) {
            *error = "uncommitted item has Unknown owner: " +
                     item_id_text(item.item);
        }
    }
    return record;
}

bool same_uncommitted_record(const Record& a, const Record& b) {
    return a.barrier == b.barrier && a.item == b.item &&
           a.disposition == b.disposition && a.pass == b.pass &&
           a.owner == b.owner && a.reason == b.reason &&
           a.outputs == b.outputs && a.output_refs == b.output_refs &&
           a.drop.has_value() == b.drop.has_value() &&
           (!a.drop.has_value() || *a.drop == *b.drop) &&
           a.gap.has_value() == b.gap.has_value() &&
           (!a.gap.has_value() || *a.gap == *b.gap);
}

struct Aggregated {
    std::vector<Record> records;  // committed records unique
    std::set<std::string> committed_keys;  // canonical item ids seen
    std::map<std::string, Record> uncommitted;  // keyed by item id + pass
    std::vector<InputDomain> domains;
    std::map<BarrierId, std::string> not_applicable;
    std::vector<PassExecution> executions;
};

bool add_domain(Aggregated* agg, const InputDomain& domain) {
    for (InputDomain& existing : agg->domains) {
        if (existing.barrier == domain.barrier && existing.id == domain.id) {
            std::vector<ItemId> merged;
            std::merge(existing.items.begin(), existing.items.end(),
                       domain.items.begin(), domain.items.end(),
                       std::back_inserter(merged));
            merged.erase(std::unique(merged.begin(), merged.end()),
                         merged.end());
            existing.items = std::move(merged);
            return true;
        }
    }
    InputDomain copy = domain;
    std::sort(copy.items.begin(), copy.items.end());
    copy.items.erase(std::unique(copy.items.begin(), copy.items.end()),
                     copy.items.end());
    agg->domains.push_back(std::move(copy));
    return true;
}

bool add_committed(Aggregated* agg, const CoverageLedgerEntry& entry,
                   std::string* error) {
    Record record = record_from_entry(entry, error);
    if (error != nullptr && !error->empty()) {
        return false;
    }
    const std::string key = item_id_text(record.item);
    if (!agg->committed_keys.insert(key).second) {
        if (error != nullptr) {
            *error = "duplicate committed item id: " + key;
        }
        return false;
    }
    if (record.committed) {
        agg->records.push_back(std::move(record));
    }
    return true;
}

bool add_uncommitted(Aggregated* agg, const CoverageItem& item,
                     const PassId& pass, std::string* error) {
    Record record = record_from_item(item.barrier, item, pass, false, error);
    if (error != nullptr && !error->empty()) {
        return false;
    }
    if (record.owner == Owner::Unknown) {
        if (error != nullptr) {
            *error = "uncommitted item has Unknown owner: " +
                     item_id_text(item.item);
        }
        return false;
    }
    const std::string key =
        item_id_text(record.item) + "|" + record.pass;
    const auto it = agg->uncommitted.find(key);
    if (it != agg->uncommitted.end()) {
        if (!same_uncommitted_record(it->second, record)) {
            if (error != nullptr) {
                *error = "conflicting duplicate uncommitted item: " +
                         item_id_text(record.item);
            }
            return false;
        }
        return true;
    }
    agg->uncommitted.emplace(key, std::move(record));
    return true;
}

void add_execution_domain(Aggregated* agg, const PassExecution& execution,
                          BarrierId skip_barrier) {
    if (!execution.declared_domain.has_value()) {
        return;
    }
    if (execution.declared_domain->barrier == skip_barrier) {
        return;
    }
    add_domain(agg, *execution.declared_domain);
}

bool add_execution_uncommitted(Aggregated* agg, const PassExecution& execution,
                               BarrierId skip_barrier, std::string* error) {
    for (const CoverageItem& item : execution.uncommitted_items) {
        const BarrierId barrier =
            execution.declared_domain.has_value()
                ? execution.declared_domain->barrier
                : item.barrier;
        if (barrier == skip_barrier) {
            continue;
        }
        if (!add_uncommitted(agg, item, execution.pass, error)) {
            return false;
        }
    }
    return true;
}

std::string record_domain(const Aggregated& agg, const Record& record) {
    for (const InputDomain& domain : agg.domains) {
        if (domain.barrier != record.barrier) {
            continue;
        }
        if (std::binary_search(domain.items.begin(), domain.items.end(),
                               record.item)) {
            return domain_id_name(domain.id);
        }
    }
    const BarrierSpec* spec = find_barrier_spec(record.barrier);
    if (spec != nullptr && spec->domain != InputDomainId::None) {
        return domain_id_name(spec->domain);
    }
    return "None";
}

std::string reason_code_for_record(const Record& record) {
    switch (record.disposition) {
        case CoverageDisposition::ExplicitDrop:
            return record.drop.has_value()
                       ? std::string(drop_reason_name(record.drop->reason))
                       : std::string();
        case CoverageDisposition::KnownGap:
            return record.gap.has_value()
                       ? std::string(gap_reason_name(record.gap->reason))
                       : std::string();
        case CoverageDisposition::Unaccounted:
            return std::string(unaccounted_reason_name(record.reason));
        default:
            return std::string();
    }
}

struct FailedPassInfo {
    PassId pass;
    std::string code;
};

std::string first_execution_code(const PassExecution& execution) {
    for (const PassDiagnostic& diagnostic : execution.report.diagnostics) {
        if (!diagnostic.code.empty()) {
            return diagnostic.code;
        }
    }
    for (const PassDiagnostic& diagnostic : execution.validation_diagnostics) {
        if (!diagnostic.code.empty()) {
            return diagnostic.code;
        }
    }
    return "failed";
}

BarrierId barrier_for_pass_id(const PassId& pass,
                              const std::vector<BarrierSpec>& specs) {
    for (const BarrierSpec& spec : specs) {
        if (std::find(spec.pass_group.begin(), spec.pass_group.end(), pass) !=
            spec.pass_group.end()) {
            return spec.id;
        }
    }
    return BarrierId::None;
}

std::optional<BarrierId> execution_barrier(
    const PassExecution& execution, const std::vector<BarrierSpec>& specs) {
    if (execution.declared_domain.has_value() &&
        execution.declared_domain->barrier != BarrierId::None) {
        return execution.declared_domain->barrier;
    }
    for (const CoverageItem& item : execution.uncommitted_items) {
        if (item.barrier != BarrierId::None) {
            return item.barrier;
        }
    }
    // M-4: P7 (and P6) keep barrier=None in their manifests; the execution is
    // attributed to B5 from the single BarrierSpec.pass_group table. This is
    // observation-only attribution and never changes the product pass manifest.
    const BarrierId mapped = barrier_for_pass_id(execution.pass, specs);
    if (mapped != BarrierId::None) {
        return mapped;
    }
    return std::nullopt;
}

std::vector<InputDomainId> obligation_domains(
    BarrierId barrier, const std::vector<BarrierSpec>& specs) {
    std::vector<InputDomainId> ids;
    const BarrierSpec* spec = nullptr;
    for (const BarrierSpec& candidate : specs) {
        if (candidate.id == barrier) {
            spec = &candidate;
            break;
        }
    }
    if (spec == nullptr) {
        return ids;
    }
    // M-5/M15: obligations come only from the single BarrierSpec domain list
    // (domain + extra_domains), deduplicated by their canonical obligation id
    // (B1_CfgIrObligations and B1_CfgIrMembers intentionally group into one
    // B1.CfgIr obligation). No second per-barrier domain list lives here.
    std::vector<std::string> seen;
    const auto add = [&](InputDomainId id) {
        if (id == InputDomainId::None) {
            return;
        }
        const std::string name = domain_id_name(id);
        if (std::find(seen.begin(), seen.end(), name) != seen.end()) {
            return;
        }
        seen.push_back(name);
        ids.push_back(id);
    };
    add(spec->domain);
    for (const InputDomainId id : spec->extra_domains) {
        add(id);
    }
    return ids;
}

bool is_obligation_domain_for(InputDomainId id, InputDomainId target) {
    return domain_id_name(id) == domain_id_name(target);
}

}  // namespace

std::string barrier_sidecar_path_for_legacy_json(
    const std::string& legacy_json_path) {
    const std::size_t slash = legacy_json_path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return kBarrierCoverageSidecarFileName;
    }
    return legacy_json_path.substr(0, slash + 1) +
           kBarrierCoverageSidecarFileName;
}

BarrierLedgerSnapshot snapshot_ledger(const BarrierLedger& ledger) {
    BarrierLedgerSnapshot snapshot;
    snapshot.entries = ledger.all_entries();
    snapshot.domains = ledger.domains();
    for (const BarrierSpec& spec : barrier_specs()) {
        const auto reason = ledger.not_applicable_reason(spec.id);
        if (reason.has_value()) {
            snapshot.not_applicable.emplace_back(spec.id, *reason);
        }
    }
    return snapshot;
}

bool serialize_barrier_sidecar(const BarrierSidecarInput& input,
                               std::string* output, std::string* error,
                               const B3TestProfile* b3_test_profile) {
    if (output == nullptr) {
        if (error != nullptr) {
            *error = "sidecar output is null";
        }
        return false;
    }
    std::string local_error;
    // M4 test-only B3 profile: the product default (null) uses the canonical
    // table copy byte-for-byte. With a profile only the B3 spec is replaced.
    std::vector<BarrierSpec> specs;
    specs.reserve(barrier_specs().size());
    for (const BarrierSpec& canonical : barrier_specs()) {
        specs.push_back(canonical);
    }
    if (b3_test_profile != nullptr) {
        const BarrierSpec* b3_spec = b3_test_profile->b3_spec();
        if (b3_spec == nullptr) {
            if (error != nullptr) {
                *error = "B3 test profile has no B3 spec";
            }
            return false;
        }
        for (BarrierSpec& spec : specs) {
            if (spec.id == BarrierId::B3_PrimitiveToComposite) {
                spec = *b3_spec;
            }
        }
    }
    Aggregated agg;
    for (const auto& [barrier, reason] : input.root_ledger.not_applicable) {
        agg.not_applicable[barrier] = reason;
    }
    for (const CoverageLedgerEntry& entry : input.root_ledger.entries) {
        if (entry.barrier != BarrierId::B0_InstructionToFunction &&
            entry.barrier != BarrierId::B1_FunctionToMachine) {
            continue;
        }
        if (!add_committed(&agg, entry, &local_error)) {
            if (error != nullptr) {
                *error = local_error;
            }
            return false;
        }
    }
    for (const InputDomain& domain : input.root_ledger.domains) {
        if (domain.barrier == BarrierId::B0_InstructionToFunction ||
            domain.barrier == BarrierId::B1_FunctionToMachine) {
            add_domain(&agg, domain);
        }
    }
    for (const CoverageLedgerEntry& entry : input.b2_ledger.entries) {
        if (entry.barrier != BarrierId::B2_MachineToAction) {
            continue;
        }
        if (!add_committed(&agg, entry, &local_error)) {
            if (error != nullptr) {
                *error = local_error;
            }
            return false;
        }
    }
    for (const InputDomain& domain : input.b2_ledger.domains) {
        if (domain.barrier == BarrierId::B2_MachineToAction) {
            add_domain(&agg, domain);
        }
    }
    for (const PassExecution& execution : input.b2_executions) {
        add_execution_domain(&agg, execution, BarrierId::None);
        if (!add_execution_uncommitted(&agg, execution, BarrierId::None,
                                       &local_error)) {
            if (error != nullptr) {
                *error = local_error;
            }
            return false;
        }
        agg.executions.push_back(execution);
    }
    for (const SidecarGenerationObservation& generation : input.generations) {
        for (const CoverageLedgerEntry& entry : generation.ledger.entries) {
            if (entry.barrier == BarrierId::B2_MachineToAction) {
                continue;  // M2: pass2 B2 is not authoritative
            }
            if (!add_committed(&agg, entry, &local_error)) {
                if (error != nullptr) {
                    *error = local_error;
                }
                return false;
            }
        }
        for (const InputDomain& domain : generation.ledger.domains) {
            if (domain.barrier != BarrierId::B2_MachineToAction) {
                add_domain(&agg, domain);
            }
        }
        for (const PassExecution& execution : generation.executions) {
            const auto barrier = execution_barrier(execution, specs);
            if (barrier.has_value() &&
                *barrier == BarrierId::B2_MachineToAction) {
                continue;  // M2: pass2 B2 failure is not authoritative
            }
            add_execution_domain(&agg, execution, BarrierId::B2_MachineToAction);
            if (!add_execution_uncommitted(
                    &agg, execution, BarrierId::B2_MachineToAction,
                    &local_error)) {
                if (error != nullptr) {
                    *error = local_error;
                }
                return false;
            }
            agg.executions.push_back(execution);
        }
        for (const CoverageItem& item : generation.writer_uncommitted_items) {
            if (!add_uncommitted(&agg, item, generation.writer_pass,
                                 &local_error)) {
                if (error != nullptr) {
                    *error = local_error;
                }
                return false;
            }
        }
        if (generation.has_writer && !generation.writer_success &&
            generation.writer_uncommitted_items.empty()) {
            const auto items = make_output_writer_failed_items(
                generation.function_ea,
                generation.writer_trace.declared_paths);
            for (const CoverageItem& item : items) {
                if (!add_uncommitted(&agg, item, generation.writer_pass,
                                     &local_error)) {
                    if (error != nullptr) {
                        *error = local_error;
                    }
                    return false;
                }
            }
        }
    }
    for (const auto& [key, record] : agg.uncommitted) {
        (void)key;
        if (record.disposition == CoverageDisposition::Unaccounted &&
            record.owner == Owner::Unknown) {
            if (error != nullptr) {
                *error = "unaccounted item has Unknown owner: " +
                         item_id_text(record.item);
            }
            return false;
        }
        if (record.barrier == BarrierId::B6_OutputToText &&
            (record.disposition == CoverageDisposition::ExplicitDrop ||
             record.disposition == CoverageDisposition::KnownGap)) {
            if (error != nullptr) {
                *error = "B6 has no drop/known-gap path";
            }
            return false;
        }
    }
    for (const Record& record : agg.records) {
        if (record.barrier == BarrierId::B6_OutputToText &&
            (record.disposition == CoverageDisposition::ExplicitDrop ||
             record.disposition == CoverageDisposition::KnownGap)) {
            if (error != nullptr) {
                *error = "B6 has no drop/known-gap path";
            }
            return false;
        }
    }
    // L-3: a barrier with items but no declared InputDomain is a structural
    // observation error; never fabricate input_items/declared_items from the
    // number of items.
    for (const BarrierSpec& spec : specs) {
        bool has_domain = false;
        for (const InputDomain& domain : agg.domains) {
            if (domain.barrier == spec.id) {
                has_domain = true;
                break;
            }
        }
        if (has_domain) {
            continue;
        }
        for (const Record& record : agg.records) {
            if (record.barrier == spec.id) {
                if (error != nullptr) {
                    *error = "barrier has committed items but no declared "
                             "input domain: " +
                             std::string(spec.name);
                }
                return false;
            }
        }
        for (const auto& [key, record] : agg.uncommitted) {
            (void)key;
            if (record.barrier == spec.id) {
                if (error != nullptr) {
                    *error = "barrier has uncommitted items but no declared "
                             "input domain: " +
                             std::string(spec.name);
                }
                return false;
            }
        }
    }
    std::vector<Record> all_records = agg.records;
    for (const auto& [key, record] : agg.uncommitted) {
        (void)key;
        all_records.push_back(record);
    }
    std::sort(all_records.begin(), all_records.end(),
              [](const Record& a, const Record& b) {
                  return std::tie(a.barrier, a.item.function_ea,
                                  a.item.source_ea, a.item.ordinal,
                                  a.item.path, a.item.kind, a.disposition,
                                  a.pass) <
                         std::tie(b.barrier, b.item.function_ea,
                                  b.item.source_ea, b.item.ordinal,
                                  b.item.path, b.item.kind, b.disposition,
                                  b.pass);
              });

    auto committed_for = [&](BarrierId barrier) {
        std::vector<const Record*> result;
        for (const Record& record : agg.records) {
            if (record.barrier == barrier && record.committed) {
                result.push_back(&record);
            }
        }
        return result;
    };
    auto uncommitted_for = [&](BarrierId barrier) {
        std::vector<const Record*> result;
        for (const auto& [key, record] : agg.uncommitted) {
            (void)key;
            if (record.barrier == barrier) {
                result.push_back(&record);
            }
        }
        return result;
    };
    auto declared_items_for = [&](BarrierId barrier) {
        std::set<ItemId> items;
        for (const InputDomain& domain : agg.domains) {
            if (domain.barrier == barrier) {
                items.insert(domain.items.begin(), domain.items.end());
            }
        }
        return items;
    };

    auto failed_pass_for = [&](BarrierId barrier)
        -> std::optional<FailedPassInfo> {
        for (const PassExecution& execution : agg.executions) {
            const auto barrier_id = execution_barrier(execution, specs);
            if (!barrier_id.has_value() || *barrier_id != barrier) {
                continue;
            }
            if (!execution.committed || !execution.report.ok ||
                !execution.uncommitted_items.empty()) {
                return FailedPassInfo{execution.pass,
                                      first_execution_code(execution)};
            }
        }
        return std::nullopt;
    };

    struct UpstreamGap {
        BarrierId barrier = BarrierId::None;
        std::string reason_code;
    };
    auto global_upstream_gap = [&](BarrierId barrier)
        -> std::optional<UpstreamGap> {
        BarrierId previous = BarrierId::None;
        std::optional<UpstreamGap> latest;
        for (const BarrierSpec& spec : specs) {
            if (spec.id == barrier) {
                break;
            }
            previous = spec.id;
            const auto failed = failed_pass_for(spec.id);
            if (failed.has_value()) {
                latest = UpstreamGap{spec.id, failed->code};
                continue;
            }
            for (const Record& record : agg.records) {
                if (record.barrier == spec.id &&
                    record.disposition == CoverageDisposition::KnownGap &&
                    record.gap.has_value()) {
                    latest = UpstreamGap{
                        spec.id, gap_reason_name(record.gap->reason)};
                    break;
                }
            }
            if (latest.has_value() && latest->barrier == spec.id) {
                continue;
            }
            for (const auto& [key, record] : agg.uncommitted) {
                (void)key;
                if (record.barrier == spec.id) {
                    latest = UpstreamGap{
                        spec.id,
                        record.pass.empty() ? std::string("NotReached")
                                            : record.pass};
                    break;
                }
            }
        }
        if (latest.has_value()) {
            return latest;
        }
        if (previous != BarrierId::None) {
            return UpstreamGap{previous, "NotReached"};
        }
        return std::nullopt;
    };

    // Global barrier state.
    struct BarrierState {
        BarrierSummary summary;
        std::string execution_status = "not_run";
        std::optional<FailedPassInfo> failed_pass;
        std::optional<UpstreamGap> upstream_gap;
        std::optional<std::string> status_reason;
        bool domain_complete = false;
    };
    auto has_domain_for = [&](BarrierId barrier) {
        for (const InputDomain& domain : agg.domains) {
            if (domain.barrier == barrier) {
                return true;
            }
        }
        return false;
    };
    auto has_execution_for = [&](BarrierId barrier) {
        for (const PassExecution& execution : agg.executions) {
            const auto mapped = execution_barrier(execution, specs);
            if (mapped.has_value() && *mapped == barrier) {
                return true;
            }
        }
        return false;
    };
    // M3b-2: the declared domain modes drive the barrier mode. A barrier with
    // only Full candidate domains is full; any RootDiagnosticOnly domain keeps
    // the conservative root-diagnostic mode. No second hard-coded B0/B1 rule.
    auto domain_mode_for = [&](BarrierId barrier) {
        bool has_domain = false;
        bool has_full = false;
        bool has_root_diagnostic = false;
        for (const InputDomain& domain : agg.domains) {
            if (domain.barrier != barrier) {
                continue;
            }
            has_domain = true;
            if (domain.mode == BarrierDomainMode::Full) {
                has_full = true;
            } else if (domain.mode == BarrierDomainMode::RootDiagnosticOnly) {
                has_root_diagnostic = true;
            }
        }
        if (!has_domain) {
            return BarrierDomainMode::NotEnumerated;
        }
        if (has_full && !has_root_diagnostic) {
            return BarrierDomainMode::Full;
        }
        if (has_root_diagnostic) {
            return BarrierDomainMode::RootDiagnosticOnly;
        }
        return has_full ? BarrierDomainMode::Full
                        : BarrierDomainMode::NotEnumerated;
    };
    std::map<BarrierId, BarrierState> states;
    for (const BarrierSpec& spec : specs) {
        BarrierState state;
        state.summary.barrier = spec.id;
        const auto committed = committed_for(spec.id);
        const auto uncommitted = uncommitted_for(spec.id);
        const auto declared = declared_items_for(spec.id);
        const bool na = spec.supports_not_applicable;
        if (na) {
            state.summary.status = BarrierStatus::NotApplicable;
            state.summary.domain_mode = BarrierDomainMode::NotEnumerated;
            const auto reason = agg.not_applicable.find(spec.id);
            state.summary.not_applicable_reason =
                reason != agg.not_applicable.end()
                    ? reason->second
                    : std::string(spec.default_not_applicable_reason);
            state.execution_status = "not_run";
        } else {
            // M-1: a declared domain (including an empty-item domain) or a
            // pass execution for the barrier is enough to be Computed. Never
            // infer status from non-empty item lists only.
            bool has_data = has_domain_for(spec.id) ||
                            has_execution_for(spec.id) || !committed.empty() ||
                            !uncommitted.empty();
            bool f1_success_outside_root_domain = false;
            if (spec.id == BarrierId::B1_FunctionToMachine && !has_data &&
                (has_domain_for(BarrierId::B2_MachineToAction) ||
                 has_execution_for(BarrierId::B2_MachineToAction) ||
                 !committed_for(BarrierId::B2_MachineToAction).empty() ||
                 !uncommitted_for(BarrierId::B2_MachineToAction).empty())) {
                // F1 succeeded (B2 has observation) but the root is not in the
                // B1 root-failure diagnostic domain: explicit partial, never a
                // fake B1 not_reached/B0 gap.
                has_data = true;
                f1_success_outside_root_domain = true;
            }
            state.summary.status = has_data ? BarrierStatus::Computed
                                            : BarrierStatus::NotReached;
            if (has_data) {
                BarrierDomainMode mode = domain_mode_for(spec.id);
                if (mode == BarrierDomainMode::NotEnumerated) {
                    mode = (spec.id == BarrierId::B0_InstructionToFunction ||
                            spec.id == BarrierId::B1_FunctionToMachine)
                               ? BarrierDomainMode::RootDiagnosticOnly
                               : BarrierDomainMode::Full;
                }
                state.summary.domain_mode = mode;
                if (f1_success_outside_root_domain) {
                    state.execution_status = "partial";
                    state.status_reason = "not_in_root_failure_domain";
                } else {
                    state.execution_status =
                        (!uncommitted.empty() ||
                         failed_pass_for(spec.id).has_value())
                            ? "failed"
                            : "complete";
                }
            } else {
                state.summary.domain_mode = BarrierDomainMode::NotEnumerated;
                state.execution_status = "not_run";
                state.upstream_gap = global_upstream_gap(spec.id);
            }
            state.failed_pass = failed_pass_for(spec.id);
        }
        // L-3: input_items/declared_items are the declared domain size only;
        // there is no item-count fallback when no InputDomain was observed.
        state.summary.input_items = declared.size();
        for (const Record* record : committed) {
            switch (record->disposition) {
                case CoverageDisposition::Transformed:
                    ++state.summary.transformed;
                    break;
                case CoverageDisposition::Preserved:
                    ++state.summary.preserved;
                    break;
                case CoverageDisposition::ExplicitDrop:
                    ++state.summary.explicit_drops;
                    if (record->drop.has_value()) {
                        if (record->drop->lifetime == DropLifetime::Temporary) {
                            ++state.summary.temporary_drops;
                        } else {
                            ++state.summary.permanent_drops;
                        }
                    }
                    break;
                case CoverageDisposition::KnownGap:
                    ++state.summary.known_gaps;
                    break;
                case CoverageDisposition::Unaccounted:
                    ++state.summary.unaccounted;
                    break;
            }
        }
        state.summary.covered = state.summary.transformed +
                                state.summary.preserved +
                                state.summary.explicit_drops;
        state.summary.accounted =
            state.summary.covered + state.summary.known_gaps;
        state.summary.domain_complete =
            state.summary.status == BarrierStatus::Computed &&
            state.summary.domain_mode == BarrierDomainMode::Full &&
            has_domain_for(spec.id) && uncommitted.empty() &&
            !state.failed_pass.has_value() &&
            committed.size() == declared.size();
        state.domain_complete = state.summary.domain_complete;
        states.emplace(spec.id, std::move(state));
    }

    // Helper counters on a set of records.
    auto count_by = [](const std::vector<const Record*>& records,
                       const std::function<std::string(const Record&)>& key) {
        std::map<std::string, std::size_t> counts;
        for (const Record* record : records) {
            const std::string value = key(*record);
            if (!value.empty()) {
                ++counts[value];
            }
        }
        std::vector<std::pair<std::string, std::size_t>> result(counts.begin(),
                                                                 counts.end());
        return result;
    };

    std::string s;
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
    s += jstr("age-engine-barrier-coverage/1") + ",\n";

    // inputs
    key(1, "inputs");
    s += "{\n";
    key(2, "asset");
    s += "{\"sha256\": " + jstr(input.inputs.asset_sha256) +
         ", \"size_bytes\": " +
         std::to_string(input.inputs.asset_size_bytes) + "},\n";
    key(2, "closure");
    s += "{\n";
    key(3, "total_lines");
    s += std::to_string(input.inputs.closure_total_lines) + ",\n";
    key(3, "comment_lines");
    s += std::to_string(input.inputs.closure_comment_lines) + ",\n";
    key(3, "blank_lines");
    s += std::to_string(input.inputs.closure_blank_lines) + ",\n";
    key(3, "data_lines");
    s += std::to_string(input.inputs.closure_data_lines) + ",\n";
    key(3, "unique_roots");
    s += std::to_string(input.inputs.closure_unique_roots) + ",\n";
    key(3, "sha256");
    s += jstr(input.inputs.closure_sha256) + ",\n";
    key(3, "tags");
    s += "{";
    static const char* kTagNames[4] = {
        "pe-entry", "call-target", "indirect-entry", "ida-fn-start"};
    for (std::size_t i = 0; i < 4; ++i) {
        if (i != 0) {
            s += ", ";
        }
        s += jstr(kTagNames[i]) + ": " +
             std::to_string(input.inputs.closure_tag_counts[i]);
    }
    s += "}\n";
    ind(2);
    s += "},\n";
    key(2, "module_id");
    s += std::to_string(input.inputs.module_id) + ",\n";
    key(2, "module_id_role");
    s += jstr(input.inputs.module_id_role) + ",\n";
    key(2, "extent_other_entries");
    s += jstr(input.inputs.extent_other_entries) + ",\n";
    key(2, "non_normal_windows");
    s += jstr(input.inputs.non_normal_windows) + ",\n";
    key(2, "ecx_role");
    s += jstr(input.inputs.ecx_role) + ",\n";
    key(2, "frame_plan");
    s += jstr(input.inputs.frame_plan) + ",\n";
    key(2, "eh_emit_plan");
    s += jstr(input.inputs.eh_emit_plan) + ",\n";
    key(2, "function_table");
    s += jstr(input.inputs.function_table) + "\n";
    ind(1);
    s += "},\n";

    // barriers
    key(1, "barriers");
    s += "[\n";
    {
        std::size_t barrier_index = 0;
        for (const BarrierSpec& spec : specs) {
            const BarrierState& state = states.at(spec.id);
            const auto committed = committed_for(spec.id);
            const auto uncommitted = uncommitted_for(spec.id);
            const auto declared = declared_items_for(spec.id);
            ind(2);
            s += "{\n";
            auto field = [&](int level, const char* name) {
                key(level, name);
            };
            field(3, "id");
            s += jstr(spec.name) + ",\n";
            field(3, "name");
            s += jstr(spec.name) + ",\n";
            field(3, "scope");
            s += jstr(barrier_scope_name(spec.scope)) + ",\n";
            field(3, "pass_group");
            s += "[";
            for (std::size_t i = 0; i < spec.pass_group.size(); ++i) {
                if (i != 0) {
                    s += ", ";
                }
                s += jstr(spec.pass_group[i]);
            }
            s += "],\n";
            field(3, "observers");
            s += "[";
            for (std::size_t i = 0; i < spec.observers.size(); ++i) {
                if (i != 0) {
                    s += ", ";
                }
                s += jstr(spec.observers[i]);
            }
            s += "],\n";
            field(3, "status");
            s += jstr(barrier_status_name(state.summary.status)) + ",\n";
            field(3, "execution_status");
            s += jstr(state.execution_status) + ",\n";
            if (state.status_reason.has_value()) {
                field(3, "status_reason");
                s += jstr(*state.status_reason) + ",\n";
            }
            field(3, "domain_mode");
            s += jstr(barrier_domain_mode_name(state.summary.domain_mode)) +
                 ",\n";
            field(3, "domain_complete");
            s += std::string(state.domain_complete ? "true" : "false") + ",\n";
            field(3, "input_domain");
            s += jstr(spec.input_domain_rule != nullptr
                          ? std::string(spec.input_domain_rule)
                          : std::string()) +
                 ",\n";
            if (state.summary.not_applicable_reason.has_value()) {
                field(3, "not_applicable_reason");
                s += jstr(*state.summary.not_applicable_reason) + ",\n";
            }
            if (state.upstream_gap.has_value()) {
                field(3, "upstream_gap");
                s += "{\"barrier\": " +
                     jstr(barrier_name(state.upstream_gap->barrier)) +
                     ", \"reason_code\": " +
                     jstr(state.upstream_gap->reason_code) + "},\n";
            }
            if (state.failed_pass.has_value()) {
                field(3, "failed_pass");
                s += "{\"pass\": " + jstr(state.failed_pass->pass) +
                     ", \"code\": " + jstr(state.failed_pass->code) + "},\n";
            }
            auto count_field = [&](const char* name, std::size_t value) {
                field(3, name);
                s += std::to_string(value) + ",\n";
            };
            count_field("input_items", state.summary.input_items);
            count_field("declared_items", state.summary.input_items);
            count_field("committed_items", committed.size());
            count_field("uncommitted_items", uncommitted.size());
            count_field("observed_items", committed.size() + uncommitted.size());
            count_field("transformed", state.summary.transformed);
            count_field("preserved", state.summary.preserved);
            count_field("explicit_drops", state.summary.explicit_drops);
            count_field("temporary_drops", state.summary.temporary_drops);
            count_field("permanent_drops", state.summary.permanent_drops);
            count_field("known_gaps", state.summary.known_gaps);
            count_field("unaccounted", state.summary.unaccounted);
            count_field("covered", state.summary.covered);
            count_field("accounted", state.summary.accounted);
            field(3, "obligations");
            s += "[";
            bool first_obligation = true;
            for (const InputDomainId obligation_id :
                 obligation_domains(spec.id, specs)) {
                if (!first_obligation) {
                    s += ",";
                }
                first_obligation = false;
                s += "\n";
                ind(4);
                std::set<ItemId> declared_domain_items;
                for (const InputDomain& domain : agg.domains) {
                    if (domain.barrier == spec.id &&
                        is_obligation_domain_for(domain.id, obligation_id)) {
                        declared_domain_items.insert(domain.items.begin(),
                                                     domain.items.end());
                    }
                }
                std::size_t obligation_committed = 0;
                std::size_t transformed = 0;
                std::size_t explicit_drops = 0;
                std::size_t known_gaps = 0;
                std::size_t unaccounted = 0;
                for (const Record* record : committed) {
                    if (declared_domain_items.count(record->item) == 0) {
                        continue;
                    }
                    ++obligation_committed;
                    switch (record->disposition) {
                        case CoverageDisposition::Transformed:
                            ++transformed;
                            break;
                        case CoverageDisposition::ExplicitDrop:
                            ++explicit_drops;
                            break;
                        case CoverageDisposition::KnownGap:
                            ++known_gaps;
                            break;
                        case CoverageDisposition::Unaccounted:
                            ++unaccounted;
                            break;
                        case CoverageDisposition::Preserved:
                            break;
                    }
                }
                const std::size_t covered =
                    transformed + explicit_drops;
                // Preserved is part of covered as well; count separately.
                std::size_t preserved = 0;
                for (const Record* record : committed) {
                    if (record->disposition != CoverageDisposition::Preserved) {
                        continue;
                    }
                    if (declared_domain_items.count(record->item) != 0) {
                        ++preserved;
                    }
                }
                const std::size_t obligation_covered =
                    covered + preserved;
                s += "{\"id\": " +
                     jstr(domain_id_name(obligation_id)) +
                     ", \"domain\": " + jstr(domain_id_name(obligation_id)) +
                     ", \"input_items\": " +
                     std::to_string(declared_domain_items.size()) +
                     ", \"committed_items\": " +
                     std::to_string(obligation_committed) +
                     ", \"transformed\": " + std::to_string(transformed) +
                     ", \"explicit_drops\": " + std::to_string(explicit_drops) +
                     ", \"known_gaps\": " + std::to_string(known_gaps) +
                     ", \"unaccounted\": " + std::to_string(unaccounted) +
                     ", \"covered\": " + std::to_string(obligation_covered) +
                     ", \"accounted\": " +
                     std::to_string(obligation_covered + known_gaps) + "}";
            }
            if (!first_obligation) {
                s += "\n";
                ind(3);
            }
            s += "],\n";
            field(3, "cfg_ir_covered");
            {
                std::size_t cfg_ir_covered = 0;
                if (spec.id == BarrierId::B1_FunctionToMachine) {
                    for (const Record* record : committed) {
                        if ((record->disposition ==
                                 CoverageDisposition::Transformed ||
                             record->disposition ==
                                 CoverageDisposition::Preserved ||
                             record->disposition ==
                                 CoverageDisposition::ExplicitDrop) &&
                            (record->item.kind == ItemKind::CfgIrMember ||
                             record->item.kind ==
                                 ItemKind::FunctionObligation)) {
                            ++cfg_ir_covered;
                        }
                    }
                }
                s += std::to_string(cfg_ir_covered) + ",\n";
            }
            auto list_field = [&](const char* name,
                                  const std::vector<std::pair<std::string,
                                                              std::size_t>>&
                                      entries) {
                field(3, name);
                s += "[";
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    if (i != 0) {
                        s += ", ";
                    }
                    s += "{\"key\": " + jstr(entries[i].first) +
                         ", \"count\": " + std::to_string(entries[i].second) +
                         "}";
                }
                s += "],\n";
            };
            list_field(
                "drops_by_reason",
                count_by(committed, [](const Record& record) {
                    if (record.disposition !=
                            CoverageDisposition::ExplicitDrop ||
                        !record.drop.has_value()) {
                        return std::string();
                    }
                    return std::string(drop_reason_name(record.drop->reason));
                }));
            list_field(
                "drops_by_lifetime",
                count_by(committed, [](const Record& record) {
                    if (record.disposition !=
                            CoverageDisposition::ExplicitDrop ||
                        !record.drop.has_value()) {
                        return std::string();
                    }
                    return std::string(
                        drop_lifetime_name(record.drop->lifetime));
                }));
            list_field(
                "known_gaps_by_owner",
                count_by(committed, [](const Record& record) {
                    if (record.disposition !=
                            CoverageDisposition::KnownGap ||
                        !record.gap.has_value()) {
                        return std::string();
                    }
                    return std::string(owner_name(record.gap->owner));
                }));
            list_field(
                "known_gaps_by_reason",
                count_by(committed, [](const Record& record) {
                    if (record.disposition !=
                            CoverageDisposition::KnownGap ||
                        !record.gap.has_value()) {
                        return std::string();
                    }
                    return std::string(gap_reason_name(record.gap->reason));
                }));
            list_field(
                "unaccounted_by_reason",
                count_by(committed, [](const Record& record) {
                    if (record.disposition !=
                        CoverageDisposition::Unaccounted) {
                        return std::string();
                    }
                    return std::string(
                        unaccounted_reason_name(record.reason));
                }));
            // Remove the trailing comma (before the newline) from the last
            // count array field so the barrier object closes as valid JSON.
            if (s.size() >= 2 && s[s.size() - 2] == ',') {
                s.erase(s.size() - 2, 1);
            }
            ind(2);
            s += "}";
            if (++barrier_index < specs.size()) {
                s += ",";
            }
            s += "\n";
        }
    }
    ind(1);
    s += "],\n";

    // items
    key(1, "items");
    s += "[";
    if (!all_records.empty()) {
        s += "\n";
    }
    for (std::size_t i = 0; i < all_records.size(); ++i) {
        const Record& record = all_records[i];
        ind(2);
        s += "{\"barrier\": " + jstr(barrier_name(record.barrier)) +
             ", \"item_id\": " + jstr(item_id_text(record.item)) +
             ", \"kind\": " + jstr(item_kind_name(record.item.kind));
        bool has_root = false;
        for (const SidecarRootObservation& root : input.roots) {
            if (root.ea == record.item.function_ea) {
                has_root = true;
                break;
            }
        }
        if (has_root) {
            s += ", \"root_ea\": ";
            append_hex_ea(&s, record.item.function_ea);
        }
        s += ", \"function_ea\": ";
        append_hex_ea(&s, record.item.function_ea);
        s += ", \"source_ea\": ";
        append_hex_ea(&s, record.item.source_ea);
        s += ", \"ordinal\": " + std::to_string(record.item.ordinal);
        if (!record.item.path.empty()) {
            s += ", \"path\": " + jstr(record.item.path);
        }
        s += ", \"sources\": ";
        append_sources(&s, record.sources);
        s += ", \"disposition\": " +
             jstr(coverage_disposition_name(record.disposition)) +
             ", \"pass\": " + jstr(record.pass) + ", \"ledger_state\": " +
             jstr(record.committed ? "committed" : "uncommitted") +
             ", \"outputs\": [";
        bool first_output = true;
        const SourceRef action_output_source =
            record.sources.empty() ? SourceRef{} : record.sources.front();
        for (const action::NodeId node : record.outputs) {
            if (!first_output) {
                s += ", ";
            }
            first_output = false;
            s += "{\"kind\": \"ActionNode\", \"id\": " +
                 std::to_string(node.value) + ", \"source\": ";
            append_single_source(&s, action_output_source);
            s += "}";
        }
        for (const CoverageOutputRef& ref : record.output_refs) {
            if (!first_output) {
                s += ", ";
            }
            first_output = false;
            s += "{\"kind\": " +
                 jstr(coverage_output_kind_name(ref.kind));
            if (ref.action_node.value != 0) {
                s += ", \"action_node\": " +
                     std::to_string(ref.action_node.value);
            }
            if (ref.item.barrier != BarrierId::None) {
                s += ", \"item_id\": " + jstr(item_id_text(ref.item));
            }
            if (!ref.out_node_path.empty()) {
                s += ", \"path\": " + jstr(ref.out_node_path);
            }
            if (ref.text_range.has_value()) {
                s += ", \"document\": " +
                     jstr(output_document_name(ref.text_range->document)) +
                     ", \"begin\": " +
                     std::to_string(ref.text_range->byte_begin) +
                     ", \"end\": " +
                     std::to_string(ref.text_range->byte_end);
            }
            if (ref.data.value != 0) {
                s += ", \"data\": " + std::to_string(ref.data.value);
            }
            s += ", \"source\": ";
            append_single_source(&s, ref.source);
            s += "}";
        }
        s += "]";
        if (record.disposition == CoverageDisposition::ExplicitDrop &&
            record.drop.has_value()) {
            s += ", \"drop_id\": " +
                 jstr(drop_id_text(record.drop->id));
        }
        if (record.disposition == CoverageDisposition::KnownGap &&
            record.gap.has_value()) {
            s += ", \"known_gap_id\": " + jstr(gap_id_text(record.gap->id));
        }
        if (record.forward_to.has_value()) {
            s += ", \"forward_to\": " +
                 jstr(barrier_name(*record.forward_to));
        }
        s += std::string(", \"terminal_legal\": ") +
             (record.terminal_legal ? "true" : "false");
        const std::string reason_code = reason_code_for_record(record);
        if (!reason_code.empty()) {
            s += ", \"reason_code\": " + jstr(reason_code);
        }
        s += ", \"owner\": " + jstr(owner_name(record.owner)) + "}";
        if (i + 1 < all_records.size()) {
            s += ",";
        }
        s += "\n";
    }
    if (!all_records.empty()) {
        ind(1);
    }
    s += "],\n";

    // drops
    std::vector<const Record*> drop_records;
    for (const Record& record : all_records) {
        if (record.disposition == CoverageDisposition::ExplicitDrop) {
            drop_records.push_back(&record);
        }
    }
    std::sort(drop_records.begin(), drop_records.end(),
              [](const Record* a, const Record* b) {
                  const std::string da =
                      a->drop.has_value() ? drop_id_text(a->drop->id) : "";
                  const std::string db =
                      b->drop.has_value() ? drop_id_text(b->drop->id) : "";
                  return da < db;
              });
    key(1, "drops");
    s += "[";
    if (!drop_records.empty()) {
        s += "\n";
    }
    for (std::size_t i = 0; i < drop_records.size(); ++i) {
        const Record& record = *drop_records[i];
        if (!record.drop.has_value()) {
            if (error != nullptr) {
                *error = "ExplicitDrop item has no DropDecision: " +
                         item_id_text(record.item);
            }
            return false;
        }
        const DropDecision& drop = *record.drop;
        ind(2);
        s += "{\"drop_id\": " + jstr(drop_id_text(drop.id)) +
             ", \"barrier\": " + jstr(barrier_name(drop.barrier)) +
             ", \"item_id\": " + jstr(item_id_text(drop.item)) +
             ", \"pass\": " + jstr(drop.pass) +
             ", \"reason_code\": " + jstr(drop_reason_name(drop.reason)) +
             ", \"lifetime\": " + jstr(drop_lifetime_name(drop.lifetime)) +
             ", \"owner\": " + jstr(owner_name(drop.owner)) +
             ", \"sources\": ";
        append_sources(&s, drop.sources);
        s += ", \"evidence\": {\"kind\": " +
             jstr(evidence_kind_name(drop.evidence.kind)) +
             ", \"detail\": " + jstr(drop.evidence.detail) +
             "}, \"effect_proof\": {\"kind\": " +
             jstr(effect_proof_kind_name(drop.effect_proof.kind)) +
             ", \"detail\": " + jstr(drop.effect_proof.detail) +
             "}, \"policy_id\": " + jstr(policy_id_name(drop.policy)) +
             ", \"ledger_state\": " +
             jstr(record.committed ? "committed" : "uncommitted") + "}";
        if (i + 1 < drop_records.size()) {
            s += ",";
        }
        s += "\n";
    }
    if (!drop_records.empty()) {
        ind(1);
    }
    s += "],\n";

    // known_gaps
    std::vector<const Record*> gap_records;
    for (const Record& record : all_records) {
        if (record.disposition == CoverageDisposition::KnownGap) {
            gap_records.push_back(&record);
        }
    }
    std::sort(gap_records.begin(), gap_records.end(),
              [](const Record* a, const Record* b) {
                  const std::string ga =
                      a->gap.has_value() ? gap_id_text(a->gap->id) : "";
                  const std::string gb =
                      b->gap.has_value() ? gap_id_text(b->gap->id) : "";
                  return ga < gb;
              });
    key(1, "known_gaps");
    s += "[";
    if (!gap_records.empty()) {
        s += "\n";
    }
    for (std::size_t i = 0; i < gap_records.size(); ++i) {
        const Record& record = *gap_records[i];
        if (!record.gap.has_value()) {
            if (error != nullptr) {
                *error = "KnownGap item has no KnownGap record: " +
                         item_id_text(record.item);
            }
            return false;
        }
        const KnownGap& gap = *record.gap;
        ind(2);
        s += "{\"gap_id\": " + jstr(gap_id_text(gap.id)) +
             ", \"barrier\": " + jstr(barrier_name(gap.item.barrier)) +
             ", \"item_id\": " + jstr(item_id_text(gap.item)) +
             ", \"recorder\": " + jstr(gap.recorder) +
             ", \"owner\": " + jstr(owner_name(gap.owner)) +
             ", \"reason_code\": " + jstr(gap_reason_name(gap.reason)) +
             ", \"target_slice\": " + jstr(gap.target_slice) +
             ", \"deferred_plan\": " + jstr(gap.deferred_plan) +
             ", \"fallback\": " + jstr(gap_fallback_name(gap.fallback)) +
             ", \"product_behavior\": " +
             jstr(gap_fallback_name(gap.product_behavior)) +
             ", \"sources\": ";
        append_sources(&s, gap.sources);
        s += ", \"effect_proof\": {\"kind\": " +
             jstr(effect_proof_kind_name(gap.effect_proof.kind)) +
             ", \"detail\": " + jstr(gap.effect_proof.detail) +
             "}, \"policy_id\": " + jstr(policy_id_name(gap.policy)) +
             ", \"ledger_state\": " +
             jstr(record.committed ? "committed" : "uncommitted") + "}";
        if (i + 1 < gap_records.size()) {
            s += ",";
        }
        s += "\n";
    }
    if (!gap_records.empty()) {
        ind(1);
    }
    s += "],\n";

    // unaccounted
    std::vector<const Record*> unaccounted_records;
    for (const Record& record : all_records) {
        if (record.disposition == CoverageDisposition::Unaccounted) {
            unaccounted_records.push_back(&record);
        }
    }
    std::sort(unaccounted_records.begin(), unaccounted_records.end(),
              [](const Record* a, const Record* b) {
                  return std::tie(a->barrier, a->item, a->reason) <
                         std::tie(b->barrier, b->item, b->reason);
              });
    key(1, "unaccounted");
    s += "[";
    if (!unaccounted_records.empty()) {
        s += "\n";
    }
    for (std::size_t i = 0; i < unaccounted_records.size(); ++i) {
        const Record& record = *unaccounted_records[i];
        if (record.owner == Owner::Unknown) {
            if (error != nullptr) {
                *error = "unaccounted item has Unknown owner: " +
                         item_id_text(record.item);
            }
            return false;
        }
        ind(2);
        s += "{\"barrier\": " + jstr(barrier_name(record.barrier)) +
             ", \"item_id\": " + jstr(item_id_text(record.item)) +
             ", \"kind\": " + jstr(item_kind_name(record.item.kind)) +
             ", \"sources\": ";
        append_sources(&s, record.sources);
        s += ", \"pass_gap\": " + jstr(record.pass) +
             ", \"reason_code\": " +
             jstr(unaccounted_reason_name(record.reason)) +
             ", \"owner\": " + jstr(owner_name(record.owner)) +
             ", \"ledger_state\": " +
             jstr(record.committed ? "committed" : "uncommitted") + "}";
        if (i + 1 < unaccounted_records.size()) {
            s += ",";
        }
        s += "\n";
    }
    if (!unaccounted_records.empty()) {
        ind(1);
    }
    s += "],\n";

    // data
    key(1, "data");
    s += "{\"status\": \"not_applicable\", \"reason\": "
         "\"no ModuleProgram/ModuleData; M6 not implemented\", "
         "\"items\": []},\n";

    // projections (per-root barriers)
    // Pre-index per-root/per-barrier observations once so the per-root barrier
    // projection below is O(roots * barriers), not O(roots * barriers *
    // records). This preserves the exact has_data/has_failure/failed_pass/
    // domain_mode/upstream_gap precedence of the original scans.
    struct PerRootBarrierFlags {
        bool has_data = false;
        bool has_failure = false;
        std::optional<FailedPassInfo> failed;
        bool has_domain = false;
        bool has_full = false;
        bool has_root_diagnostic = false;
        std::optional<UpstreamGap> exec_failure;
        std::optional<UpstreamGap> record_gap;
        std::optional<UpstreamGap> uncommitted_gap;
    };
    std::map<guest_ea, std::map<BarrierId, PerRootBarrierFlags>> root_flags;
    auto flags_for = [&](guest_ea ea, BarrierId barrier) -> PerRootBarrierFlags& {
        return root_flags[ea][barrier];
    };
    for (const Record& record : agg.records) {
        PerRootBarrierFlags& flags =
            flags_for(record.item.function_ea, record.barrier);
        flags.has_data = true;
        if (record.disposition == CoverageDisposition::KnownGap &&
            record.gap.has_value() && !flags.record_gap.has_value()) {
            flags.record_gap =
                UpstreamGap{record.barrier,
                            gap_reason_name(record.gap->reason)};
        }
    }
    for (const auto& [key, record] : agg.uncommitted) {
        (void)key;
        PerRootBarrierFlags& flags =
            flags_for(record.item.function_ea, record.barrier);
        flags.has_data = true;
        flags.has_failure = true;
        if (!flags.uncommitted_gap.has_value()) {
            flags.uncommitted_gap = UpstreamGap{
                record.barrier,
                record.pass.empty() ? std::string("NotReached")
                                    : record.pass};
        }
    }
    for (const InputDomain& domain : agg.domains) {
        for (const ItemId& item : domain.items) {
            PerRootBarrierFlags& flags =
                flags_for(item.function_ea, domain.barrier);
            flags.has_data = true;
            flags.has_domain = true;
            if (domain.mode == BarrierDomainMode::Full) {
                flags.has_full = true;
            } else if (domain.mode ==
                       BarrierDomainMode::RootDiagnosticOnly) {
                flags.has_root_diagnostic = true;
            }
        }
    }
    for (const PassExecution& execution : agg.executions) {
        const auto barrier = execution_barrier(execution, specs);
        if (!barrier.has_value()) {
            continue;
        }
        std::set<guest_ea> unique;
        if (execution.function_ea != 0) {
            unique.insert(execution.function_ea);
        }
        for (const CoverageItem& item : execution.uncommitted_items) {
            unique.insert(item.item.function_ea);
        }
        if (execution.declared_domain.has_value()) {
            for (const ItemId& item : execution.declared_domain->items) {
                unique.insert(item.function_ea);
            }
        }
        std::vector<guest_ea> matched_roots(unique.begin(), unique.end());
        const bool failed_exec = !execution.committed ||
                                 !execution.report.ok ||
                                 !execution.uncommitted_items.empty();
        for (const guest_ea root_ea : matched_roots) {
            PerRootBarrierFlags& flags = flags_for(root_ea, *barrier);
            flags.has_data = true;
            if (failed_exec) {
                flags.has_failure = true;
                if (!flags.failed.has_value()) {
                    flags.failed = FailedPassInfo{
                        execution.pass, first_execution_code(execution)};
                }
                if (!flags.exec_failure.has_value()) {
                    flags.exec_failure = UpstreamGap{
                        *barrier, first_execution_code(execution)};
                }
            }
        }
    }
    auto root_barrier_status = [&](const SidecarRootObservation& root,
                                   const BarrierSpec& spec)
        -> BarrierState {
        BarrierState state;
        state.summary.barrier = spec.id;
        if (spec.supports_not_applicable) {
            state.summary.status = BarrierStatus::NotApplicable;
            state.summary.domain_mode = BarrierDomainMode::NotEnumerated;
            const auto reason = agg.not_applicable.find(spec.id);
            state.summary.not_applicable_reason =
                reason != agg.not_applicable.end()
                    ? reason->second
                    : std::string(spec.default_not_applicable_reason);
            state.execution_status = "not_run";
            return state;
        }
        const auto root_it = root_flags.find(root.ea);
        const PerRootBarrierFlags* flags = nullptr;
        if (root_it != root_flags.end()) {
            const auto barrier_it = root_it->second.find(spec.id);
            if (barrier_it != root_it->second.end()) {
                flags = &barrier_it->second;
            }
        }
        bool has_data = flags != nullptr && flags->has_data;
        bool has_failure = flags != nullptr && flags->has_failure;
        bool f1_success_outside_root_domain = false;
        std::optional<FailedPassInfo> failed =
            flags != nullptr ? flags->failed : std::nullopt;
        if (spec.id == BarrierId::B1_FunctionToMachine && !has_data &&
            root_it != root_flags.end()) {
            const auto b2_it =
                root_it->second.find(BarrierId::B2_MachineToAction);
            if (b2_it != root_it->second.end() && b2_it->second.has_data) {
            // F1 succeeded (B2 observation exists) but this root is not in the
            // B1 root-failure diagnostic domain. Explicit partial state, never
            // a fake B1 not_reached/B0 gap.
            has_data = true;
            f1_success_outside_root_domain = true;
            }
        }
        if (has_data) {
            state.summary.status = BarrierStatus::Computed;
            BarrierDomainMode mode = BarrierDomainMode::NotEnumerated;
            if (flags != nullptr && flags->has_domain) {
                if (flags->has_full && !flags->has_root_diagnostic) {
                    mode = BarrierDomainMode::Full;
                } else if (flags->has_root_diagnostic) {
                    mode = BarrierDomainMode::RootDiagnosticOnly;
                } else if (flags->has_full) {
                    mode = BarrierDomainMode::Full;
                }
            }
            if (mode == BarrierDomainMode::NotEnumerated) {
                mode = (spec.id == BarrierId::B0_InstructionToFunction ||
                        spec.id == BarrierId::B1_FunctionToMachine)
                           ? BarrierDomainMode::RootDiagnosticOnly
                           : BarrierDomainMode::Full;
            }
            state.summary.domain_mode = mode;
            if (f1_success_outside_root_domain) {
                state.execution_status = "partial";
                state.status_reason = "not_in_root_failure_domain";
            } else {
                state.execution_status = has_failure ? "failed" : "complete";
            }
            state.failed_pass = failed;
        } else {
            state.summary.status = BarrierStatus::NotReached;
            state.summary.domain_mode = BarrierDomainMode::NotEnumerated;
            state.execution_status = "not_run";
            // M-2: the nearest (highest) earlier barrier with a root gap or
            // failure wins; B0's universal root gap never hides a closer
            // B1/B4/B5 failure. Fall back to the immediate predecessor.
            BarrierId previous = BarrierId::None;
            std::optional<UpstreamGap> latest;
            for (const BarrierSpec& earlier : specs) {
                if (earlier.id == spec.id) {
                    break;
                }
                previous = earlier.id;
                const PerRootBarrierFlags* earlier_flags = nullptr;
                if (root_it != root_flags.end()) {
                    const auto it = root_it->second.find(earlier.id);
                    if (it != root_it->second.end()) {
                        earlier_flags = &it->second;
                    }
                }
                if (earlier_flags == nullptr) {
                    continue;
                }
                if (earlier_flags->exec_failure.has_value()) {
                    latest = earlier_flags->exec_failure;
                    continue;
                }
                if (earlier_flags->record_gap.has_value()) {
                    latest = earlier_flags->record_gap;
                    continue;
                }
                if (earlier_flags->uncommitted_gap.has_value()) {
                    latest = earlier_flags->uncommitted_gap;
                }
            }
            if (latest.has_value()) {
                state.upstream_gap = latest;
            } else if (previous != BarrierId::None) {
                state.upstream_gap = UpstreamGap{previous, "NotReached"};
            }
        }
        return state;
    };

    key(1, "projections");
    s += "{\n";
    key(2, "closure_coverage_json");
    s += jstr("closure-coverage.json") + ",\n";
    key(2, "closure_coverage_schema");
    s += jstr("age-engine-closure-coverage/1") + ",\n";
    key(2, "roots");
    s += "[";
    if (!input.roots.empty()) {
        s += "\n";
    }
    for (std::size_t i = 0; i < input.roots.size(); ++i) {
        const SidecarRootObservation& root = input.roots[i];
        ind(3);
        s += "{\"ea\": ";
        append_hex_ea(&s, root.ea);
        s += ", \"tag\": " + jstr(root.tag) +
             ", \"legacy_headline\": " + jstr(root.legacy_headline) +
             ", \"barriers\": [";
        std::size_t barrier_index = 0;
        for (const BarrierSpec& spec : specs) {
            if (barrier_index++ != 0) {
                s += ", ";
            }
            const BarrierState state = root_barrier_status(root, spec);
            s += "{\"id\": " + jstr(spec.name) +
                 ", \"status\": " +
                 jstr(barrier_status_name(state.summary.status)) +
                 ", \"domain_mode\": " +
                 jstr(barrier_domain_mode_name(state.summary.domain_mode)) +
                 ", \"execution_status\": " +
                 jstr(state.execution_status);
            if (state.status_reason.has_value()) {
                s += ", \"status_reason\": " +
                     jstr(*state.status_reason);
            }
            if (state.upstream_gap.has_value()) {
                s += ", \"upstream_gap\": {\"barrier\": " +
                     jstr(barrier_name(state.upstream_gap->barrier)) +
                     ", \"reason_code\": " +
                     jstr(state.upstream_gap->reason_code) + "}";
            }
            if (state.summary.not_applicable_reason.has_value()) {
                s += ", \"not_applicable_reason\": " +
                     jstr(*state.summary.not_applicable_reason);
            }
            if (state.failed_pass.has_value()) {
                s += ", \"failed_pass\": {\"pass\": " +
                     jstr(state.failed_pass->pass) + ", \"code\": " +
                     jstr(state.failed_pass->code) + "}";
            }
            s += "}";
        }
        s += "]}";
        if (i + 1 < input.roots.size()) {
            s += ",";
        }
        s += "\n";
    }
    if (!input.roots.empty()) {
        ind(2);
    }
    s += "]\n";
    ind(1);
    s += "},\n";

    // histograms
    key(1, "histograms");
    s += "{\n";
    struct HistKey {
        std::string barrier;
        std::string disposition;
        std::string pass;
        std::string kind;
        std::string reason_code;
        std::string owner;
        std::string ledger_state;
        bool operator<(const HistKey& other) const {
            return std::tie(barrier, disposition, pass, kind, reason_code,
                            owner, ledger_state) <
                   std::tie(other.barrier, other.disposition, other.pass,
                            other.kind, other.reason_code, other.owner,
                            other.ledger_state);
        }
    };
    std::map<HistKey, std::size_t> histogram;
    for (const Record& record : all_records) {
        HistKey key;
        key.barrier = barrier_name(record.barrier);
        key.disposition = coverage_disposition_name(record.disposition);
        key.pass = record.pass;
        key.kind = item_kind_name(record.item.kind);
        key.reason_code = reason_code_for_record(record);
        key.owner = owner_name(record.owner);
        key.ledger_state = record.committed ? "committed" : "uncommitted";
        ++histogram[key];
    }
    key(2, "by_disposition");
    s += "[";
    {
        bool first = true;
        for (const auto& [key_value, count] : histogram) {
            if (!first) {
                s += ", ";
            }
            first = false;
            s += "{\"barrier\": " + jstr(key_value.barrier) +
                 ", \"disposition\": " + jstr(key_value.disposition) +
                 ", \"pass\": " + jstr(key_value.pass) +
                 ", \"kind\": " + jstr(key_value.kind) +
                 ", \"reason_code\": " + jstr(key_value.reason_code) +
                 ", \"owner\": " + jstr(key_value.owner) +
                 ", \"ledger_state\": " + jstr(key_value.ledger_state) +
                 ", \"count\": " + std::to_string(count) + "}";
        }
    }
    s += "],\n";
    key(2, "by_fallback");
    s += "[";
    {
        struct FallbackKey {
            std::string barrier;
            std::string fallback;
            std::string product_behavior;
            bool operator<(const FallbackKey& other) const {
                return std::tie(barrier, fallback, product_behavior) <
                       std::tie(other.barrier, other.fallback,
                                other.product_behavior);
            }
        };
        std::map<FallbackKey, std::size_t> fallback_counts;
        for (const Record& record : all_records) {
            if (record.disposition != CoverageDisposition::KnownGap ||
                !record.gap.has_value()) {
                continue;
            }
            FallbackKey key_value{barrier_name(record.barrier),
                                  gap_fallback_name(record.gap->fallback),
                                  gap_fallback_name(
                                      record.gap->product_behavior)};
            ++fallback_counts[key_value];
        }
        bool first = true;
        for (const auto& [key_value, count] : fallback_counts) {
            if (!first) {
                s += ", ";
            }
            first = false;
            s += "{\"barrier\": " + jstr(key_value.barrier) +
                 ", \"fallback\": " + jstr(key_value.fallback) +
                 ", \"product_behavior\": " +
                 jstr(key_value.product_behavior) +
                 ", \"count\": " + std::to_string(count) + "}";
        }
    }
    s += "]\n";
    ind(1);
    s += "}\n";

    // Close top-level.
    s += "}\n";
    *output = std::move(s);
    return true;
}

}  // namespace age::engine::codegen
